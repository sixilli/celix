#include "editor/command.h"

#include <stdio.h>

#include "core/array.h"
#include "core/autopair.h"
#include "core/date.h"
#include "core/comment.h"
#include "core/diff.h"
#include "core/grapheme.h"
#include "core/motion.h"
#include "core/num.h"
#include "core/number.h"
#include "core/path.h"
#include "core/reflow.h"
#include "core/regex.h"
#include "core/sort.h"
#include "core/str.h"
#include "core/strbuf.h"
#include "core/text.h"
#include "core/textobject.h"
#include "core/utf8.h"
#include "core/wrap.h"
#include "editor/config.h"
#include "editor/cursor.h"
#include "editor/file_load.h"
#include "editor/file_picker.h"
#include "editor/global_search.h"
#include "editor/vcs.h"
#include "editor/goto_file.h"
#include "editor/jump_picker.h"
#include "editor/mark_picker.h"
#include "editor/recent_files.h"
#include "editor/register_picker.h"
#include "editor/palette.h"
#include "editor/search.h"
#include "editor/shell.h"
#include "platform/clipboard.h"
#include "platform/file.h"
#include "platform/os.h"
#include "syntax/locals.h"

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

CommandContext command_context(Editor *ed) {
    return (CommandContext){ed,        ed->window, ed->buffer,        ed->view,
                            ed->doc,   ed->count,  ed->register_name, ed->scratch, {0}};
}

static isize count_or_one(const CommandContext *cc) {
    return cc->count > 0 ? cc->count : 1;
}

static bool extending(const Editor *ed) {
    return ed->mode == MODE_SELECT;
}

// Rewrites every range through `fn` and makes the result the selection.
// `arg` is passed through to `fn` untouched.
typedef Range (*RangeFn)(const CommandContext *cc, Rope text, Range r, const void *arg);

static Status map_ranges(const CommandContext *cc, RangeFn fn, const void *arg) {
    const Selection *sel = &cc->doc->selection;
    Range *ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
    isize i;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        ranges[i] = fn(cc, cc->doc->text, sel->items[i], arg);
    }
    return editor_select(cc->ed, ranges, sel->len, sel->primary);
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
// are positions in the text as the edits leave it, `primary` the index of
// the primary one among them. With no edits, only the selection changes.
static Status apply_edits_select(Editor *ed, const TextEdit *edits, isize count,
                                 const Range *ranges, isize range_count, isize primary) {
    Transaction t = {0};
    if (count == 0) return editor_select(ed, ranges, range_count, primary);
    TRY(changeset_from_edits(ed->scratch, ed->doc->text.len, edits, count, &t.changes));
    TRY(selection_from_ranges(ed->scratch, ranges, range_count, primary, &t.selection));
    return document_apply(ed->doc, &t);
}

// The same, with a range afterwards for each replacement, selecting the text
// that replaced it; the one for edits[primary] is the primary.
static Status apply_edits_reselect(Editor *ed, const TextEdit *edits, isize count, isize primary) {
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, count);
    isize i, shift = 0;
    if (count == 0) return CX_OK;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        isize start = edits[i].from + shift;
        ranges[i] = range_new(start, start + edits[i].text.len);
        shift += edits[i].text.len - (edits[i].to - edits[i].from);
    }
    return apply_edits_select(ed, edits, count, ranges, count, primary);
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
typedef isize (*TargetFn)(const CommandContext *cc, Rope text, isize cursor);

typedef struct MoveArg {
    TargetFn target;
} MoveArg;

static Range move_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const MoveArg *move = arg;
    // In insert mode the cursor is a bar between characters and stays one.
    if (cc->ed->mode == MODE_INSERT) return range_point(move->target(cc, text, r.head));
    return cursor_move(text, r, move->target(cc, text, cursor_pos(text, r)), extending(cc->ed));
}

static Status move_cursors(const CommandContext *cc, TargetFn target) {
    MoveArg move = {target};
    editor_forget_insert_selection(cc->ed);
    return map_ranges(cc, move_range, &move);
}

static isize target_left(const CommandContext *cc, Rope text, isize c) {
    return motion_left(text, c, count_or_one(cc));
}

static isize target_right(const CommandContext *cc, Rope text, isize c) {
    return motion_right(text, c, count_or_one(cc));
}

static isize target_line_start(const CommandContext *cc, Rope text, isize c) {
    (void)cc;
    return text_line_start(text, c);
}

// The last character of the line, rather than the line break after it. In
// insert mode, where the cursor sits between characters, the end itself.
static isize target_line_end(const CommandContext *cc, Rope text, isize c) {
    isize start = text_line_start(text, c), end = text_line_end(text, c);
    if (cc->ed->mode == MODE_INSERT) return end;
    return end > start ? text_prev_grapheme(text, end) : end;
}

static isize target_first_nonblank(const CommandContext *cc, Rope text, isize c) {
    (void)cc;
    return text_indent_end(text, c);
}

// With a count, the start of that line; otherwise the first line.
static isize target_file_start(const CommandContext *cc, Rope text, isize c) {
    (void)c;
    if (cc->count > 0) return rope_line_to_byte(text, cc->count - 1);
    return 0;
}

static isize target_last_line(const CommandContext *cc, Rope text, isize c) {
    (void)cc;
    (void)c;
    return text_last_line_start(text);
}

// With a count, that line; otherwise the last line.
static isize target_line_number(const CommandContext *cc, Rope text, isize c) {
    if (cc->count > 0) return target_file_start(cc, text, c);
    return target_last_line(cc, text, c);
}

// The column given as a count, on the cursor's line.
static isize target_column(const CommandContext *cc, Rope text, isize c) {
    return text_at_column(text, text_line_start(text, c), count_or_one(cc) - 1,
                          editor_columns(cc->ed));
}

// The rows of text in the window being edited.
static i32 window_rows(const CommandContext *cc) {
    return editor_window_area(cc->ed, cc->window).height;
}

// The start of the row `offset` rows from the top of the window, or of the text's last row if
// the text ends sooner; a negative `offset` counts from the bottom of the window.
static isize window_row_start(const CommandContext *cc, isize offset) {
    return view_row_start(cc->view, cc->doc, offset < 0 ? window_rows(cc) + offset : offset,
                          editor_window_area(cc->ed, cc->window).width, editor_columns(cc->ed),
                          cc->ed->soft_wrap);
}

static isize target_window_top(const CommandContext *cc, Rope text, isize c) {
    (void)text;
    (void)c;
    // As near the top as the cursor may be without the view scrolling.
    if (window_row_start(cc, 0) == 0) return 0;
    return window_row_start(cc, view_margin(window_rows(cc), cc->ed->scrolloff));
}

static isize target_window_center(const CommandContext *cc, Rope text, isize c) {
    (void)text;
    (void)c;
    return window_row_start(cc, window_rows(cc) / 2);
}

static isize target_window_bottom(const CommandContext *cc, Rope text, isize c) {
    (void)text;
    (void)c;
    // As near the bottom as the cursor may be without the view scrolling.
    if (window_row_start(cc, -1) == window_row_start(cc, window_rows(cc))) {
        return window_row_start(cc, -1);
    }
    return window_row_start(cc, -1 - view_margin(window_rows(cc), cc->ed->scrolloff));
}

static Status cmd_move_left(const CommandContext *cc) { return move_cursors(cc, target_left); }
static Status cmd_move_right(const CommandContext *cc) { return move_cursors(cc, target_right); }
static Status cmd_goto_line_start(const CommandContext *cc) { return move_cursors(cc, target_line_start); }
static Status cmd_goto_line_end(const CommandContext *cc) { return move_cursors(cc, target_line_end); }
static Status cmd_goto_first_nonblank(const CommandContext *cc) {
    return move_cursors(cc, target_first_nonblank);
}

// Moves far: where the cursors left from is recorded as a jump.
static Status jump_move(const CommandContext *cc, TargetFn target) {
    TRY(editor_record_jump(cc->ed));
    return move_cursors(cc, target);
}

// Moves to a line of the file: `line`, FILE_LOAD_LAST_LINE, or 0 for one
// `target` cannot miss. In a file that is still being read the line may not
// have come, and the last line is not the file's yet: the cursor is to go
// there when it has (file_load_goto). Extending a selection is not taken up
// again like that.
static Status goto_file_line(const CommandContext *cc, TargetFn target, isize line) {
    TRY(jump_move(cc, target));
    if (cc->doc->load) {
        file_load_goto(cc->doc->load, cc->doc, extending(cc->ed) ? 0 : line, 1);
    }
    return CX_OK;
}

static Status cmd_goto_file_start(const CommandContext *cc) {
    return goto_file_line(cc, target_file_start, cc->count);
}
static Status cmd_goto_last_line(const CommandContext *cc) {
    return goto_file_line(cc, target_last_line, FILE_LOAD_LAST_LINE);
}
static Status cmd_goto_line(const CommandContext *cc) {
    return goto_file_line(cc, target_line_number,
                          cc->count > 0 ? cc->count : FILE_LOAD_LAST_LINE);
}
static Status cmd_goto_column(const CommandContext *cc) { return move_cursors(cc, target_column); }

// In a context made now: a picker's choice calls this after opening the file
// it goes to.
Status command_goto_line(Editor *ed, isize line) {
    CommandContext cc = command_context(ed);
    cc.count = line;
    ed->count = 0;
    return cmd_goto_line(&cc);
}

static Status cmd_goto_window_top(const CommandContext *cc) { return move_cursors(cc, target_window_top); }
static Status cmd_goto_window_center(const CommandContext *cc) {
    return move_cursors(cc, target_window_center);
}
static Status cmd_goto_window_bottom(const CommandContext *cc) {
    return move_cursors(cc, target_window_bottom);
}

// --- Lines: each cursor keeps the column it aims for across a run of moves ---

typedef struct LinesArg {
    isize lines; // negative for up
    // By rows on the screen as soft wrap draws them (core/wrap), each
    // `width` columns of text, rather than by lines of the text.
    bool rows;
    i32 width;
} LinesArg;

// Moves a cursor by lines or rows, keeping its goal column. Outside insert
// mode a cursor does not go down onto the empty line that a final line break
// leaves, where there is nothing to act on: it stops on the line before.
static Range lines_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const LinesArg *by = arg;
    const Editor *ed = cc->ed;
    isize c = ed->mode == MODE_INSERT ? r.head : cursor_pos(text, r);
    TextColumns cols = editor_columns(ed);
    isize goal = ed->goals_live ? r.goal : by->rows ? -1 : document_column(cc->doc, c, cols);
    isize target = by->rows ? view_wrap_move(cc->view, cc->doc, c, by->lines, by->width, cols,
                                             &goal)
                   : by->lines >= 0 ? motion_down(text, c, by->lines, cols, &goal)
                                    : motion_up(text, c, -by->lines, cols, &goal);
    Range moved;
    if (ed->mode != MODE_INSERT && target == text.len && c < text.len &&
        text_last_line_start(text) < rope_line_to_byte(text, text.newlines)) {
        target = by->rows ? view_wrap_move(cc->view, cc->doc, target, -1, by->width, cols, &goal)
                          : motion_up(text, target, 1, cols, &goal);
    }
    moved = ed->mode == MODE_INSERT ? range_point(target)
                                          : cursor_move(text, r, target, extending(ed));
    moved.goal = goal;
    return moved;
}

// How to move `lines` rows on the screen of the window being edited: by
// rows under soft wrap, where they differ from lines, else by lines.
static LinesArg screen_rows(const CommandContext *cc, isize lines) {
    return (LinesArg){lines, cc->ed->soft_wrap,
                      view_wrap_width(cc->view, cc->doc,
                                      editor_window_area(cc->ed, cc->window).width)};
}

// Moves every cursor as `by` says; the goals the cursors aim for stay live
// after the command.
static Status move_vertically(const CommandContext *cc, LinesArg by) {
    cc->ed->vertical_move = true;
    editor_forget_insert_selection(cc->ed);
    return map_ranges(cc, lines_range, &by);
}

static Status cmd_move_down(const CommandContext *cc) {
    return move_vertically(cc, (LinesArg){count_or_one(cc), false, 0});
}
static Status cmd_move_up(const CommandContext *cc) {
    return move_vertically(cc, (LinesArg){-count_or_one(cc), false, 0});
}
static Status cmd_move_visual_line_down(const CommandContext *cc) {
    return move_vertically(cc, screen_rows(cc, count_or_one(cc)));
}
static Status cmd_move_visual_line_up(const CommandContext *cc) {
    return move_vertically(cc, screen_rows(cc, -count_or_one(cc)));
}

// --- Words: the selection becomes what the cursor crossed --------------------

typedef struct WordMove {
    bool big;
    bool sub; // the parts of a name, not words
    int kind; // 0: next word start, 1: previous word start, 2: next word end
} WordMove;

// Where the word motion `w` of `kind` (as WordMove.kind) goes from `pos`.
static isize word_target(const WordMove *w, int kind, Rope text, isize pos) {
    if (w->sub) {
        if (kind == 0) return motion_next_subword_start(text, pos);
        return kind == 1 ? motion_prev_subword_start(text, pos)
                         : motion_next_subword_end(text, pos);
    }
    if (kind == 0) return motion_next_word_start(text, pos, w->big);
    return kind == 1 ? motion_prev_word_start(text, pos, w->big)
                     : motion_next_word_end(text, pos, w->big);
}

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
        target = word_target(w, 0, text, start);
        // A word of one character under a bare cursor is already all that
        // is selected: the step goes on from past it, or repeating the key
        // would never leave it.
        if (!onward && target == after) {
            start = motion_skip_line_breaks(text, after, true);
            target = word_target(w, 0, text, start);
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
        target = word_target(w, 2, text, past);
    } else if (backward) {
        start = motion_skip_line_breaks(text, r.head, false);
        target = word_target(w, 1, text, start);
    } else {
        // Back to the start of the word the cursor is in, taking the
        // cursor's character along; or, from the first letter of a word,
        // to the start of the word before, leaving that letter out.
        start = motion_skip_line_breaks(text, after, false);
        target = word_target(w, 1, text, start);
        if (target == c) {
            start = motion_skip_line_breaks(text, c, false);
            target = word_target(w, 1, text, start);
        }
    }
    return target == start ? r : range_new(start, target);
}

static Range word_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const WordMove *word = arg;
    isize n = count_or_one(cc), i;
    Range stepped = extending(cc->ed) ? cursor_move(text, r, cursor_pos(text, r), false) : r;
    isize cursor;

    for (i = 0; i < n; i++) stepped = word_step(text, stepped, word);
    if (!extending(cc->ed)) return stepped;

    // Extending: keep the anchor, and put the cursor on the last character
    // the steps crossed.
    if (range_eq(stepped, cursor_move(text, r, cursor_pos(text, r), false))) return r;
    cursor = stepped.head > stepped.anchor ? text_prev_grapheme(text, stepped.head) : stepped.head;
    return cursor_move(text, r, cursor, true);
}

static Status move_word(const CommandContext *cc, int kind, bool big, bool sub) {
    WordMove word = {big, sub, kind};
    return map_ranges(cc, word_range, &word);
}

static Status cmd_next_word_start(const CommandContext *cc) { return move_word(cc, 0, false, false); }
static Status cmd_prev_word_start(const CommandContext *cc) { return move_word(cc, 1, false, false); }
static Status cmd_next_word_end(const CommandContext *cc) { return move_word(cc, 2, false, false); }
static Status cmd_next_long_word_start(const CommandContext *cc) { return move_word(cc, 0, true, false); }
static Status cmd_prev_long_word_start(const CommandContext *cc) { return move_word(cc, 1, true, false); }
static Status cmd_next_long_word_end(const CommandContext *cc) { return move_word(cc, 2, true, false); }
static Status cmd_next_subword_start(const CommandContext *cc) { return move_word(cc, 0, false, true); }
static Status cmd_prev_subword_start(const CommandContext *cc) { return move_word(cc, 1, false, true); }
static Status cmd_next_subword_end(const CommandContext *cc) { return move_word(cc, 2, false, true); }

// --- Paragraphs: the selection becomes what the cursor crossed ------------------

// As with words, a step carries on from the far end of a selection left by
// a step the same way. Extending puts the cursor on the last character
// crossed.
static Range paragraph_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    bool forward = *(const bool *)arg;
    isize c = cursor_pos(text, r), after = text_next_grapheme(text, c);
    bool wide = range_len(r) > after - c;
    bool onward = wide && (forward ? r.head > r.anchor : r.head < r.anchor);
    isize from = onward ? r.head : c, target;
    target = forward ? motion_next_paragraph(text, from, count_or_one(cc))
                     : motion_prev_paragraph(text, from, count_or_one(cc));
    if (target == from) return r;
    if (extending(cc->ed)) {
        return cursor_move(text, r, forward ? text_prev_grapheme(text, target) : target, true);
    }
    if (forward) return range_new(from, target);
    return range_new(onward ? from : after, target);
}

static Status move_paragraph(const CommandContext *cc, bool forward) {
    return map_ranges(cc, paragraph_range, &forward);
}

static Status cmd_goto_next_paragraph(const CommandContext *cc) { return move_paragraph(cc, true); }
static Status cmd_goto_prev_paragraph(const CommandContext *cc) { return move_paragraph(cc, false); }

// --- Find a character: f, t, F, T ----------------------------------------------

// The start of the cluster holding the `count`-th occurrence of `ch` after
// the character at `from` (forwards) or before it (backwards), or -1. So a
// line feed is found as the "\r\n" it ends.
static isize find_occurrence(Rope text, isize from, u32 ch, bool forward, isize count) {
    isize pos = from;
    if (forward) {
        pos = text_next_grapheme(text, from);
        while (pos < text.len) {
            Utf8Decoded d = text_codepoint_at(text, pos);
            if (d.codepoint == ch && --count == 0) return text_cluster_start(text, pos);
            pos += d.len;
        }
        return -1;
    }
    while (pos > 0) {
        pos = text_prev_codepoint(text, pos);
        if (text_codepoint_at(text, pos).codepoint == ch && --count == 0) {
            return text_cluster_start(text, pos);
        }
    }
    return -1;
}

// Selects from the cursor to the character found (or to just short of it).
// Short of it, the search starts past the character next to the cursor, so
// that from just short of one occurrence it goes on to the next.
static Range find_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const Editor *ed = cc->ed;
    isize c = cursor_pos(text, r);
    isize start = !ed->find_till     ? c
                  : ed->find_forward ? text_next_grapheme(text, c)
                                     : text_prev_grapheme(text, c);
    isize found = find_occurrence(text, start, ed->find_char, ed->find_forward, count_or_one(cc));
    isize pos;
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
u32 command_key_char(Key key) {
    if (key.mods & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_SUPER)) return 0;
    if (key.code == KEY_ENTER) return '\n';
    if (key.code == KEY_TAB) return '\t';
    return key_is_char(key) ? key.code : 0;
}

static Status find_next_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    if (ch == 0) return CX_OK; // Escape, or any other non-character: cancel
    cc->ed->find_char = ch;
    cc->ed->find_valid = true;
    return map_ranges(cc, find_range, NULL);
}

static Status begin_find(Editor *ed, bool forward, bool till) {
    ed->find_forward = forward;
    ed->find_till = till;
    ed->next_key = find_next_key;
    return CX_OK;
}

static Status cmd_find_next_char(const CommandContext *cc) { return begin_find(cc->ed, true, false); }
static Status cmd_find_till_char(const CommandContext *cc) { return begin_find(cc->ed, true, true); }
static Status cmd_find_prev_char(const CommandContext *cc) { return begin_find(cc->ed, false, false); }
static Status cmd_till_prev_char(const CommandContext *cc) { return begin_find(cc->ed, false, true); }

static Status cmd_repeat_last_motion(const CommandContext *cc) {
    if (!cc->ed->find_valid) return CX_OK;
    return map_ranges(cc, find_range, NULL);
}

// --- Jump to a word by its label: g w ------------------------------------------

// The most words of the window looked at for labels, nearest the cursor
// first among those; a window of text that is nothing but words has fewer.
#define GOTO_WORD_CANDIDATES_MAX 16384

// The second key of a label: the cursor goes to the word it names, which
// becomes the selection (in select mode the selection reaches to it), and
// the place left is a jump. Any other key cancels.
static Status goto_word_second_key(const CommandContext *cc, Key key) {
    Editor *ed = cc->ed;
    u32 ch = command_key_char(key);
    Rope text = cc->doc->text;
    Range primary = selection_primary(&cc->doc->selection), r;
    isize pos, end;
    if (ch == 0 || ch >= 0x80 ||
        !jump_label_find(ed->jump_labels, ed->jump_label_count, ed->jump_label_first, (u8)ch,
                         &pos)) {
        return CX_OK;
    }
    end = motion_word_end(text, pos, false);
    TRY(editor_record_jump(ed));
    if (extending(ed)) {
        isize target = pos > cursor_pos(text, primary) ? text_prev_grapheme(text, end) : pos;
        r = cursor_move(text, primary, target, true);
    } else {
        r = range_new(pos, end);
    }
    return editor_select(ed, &r, 1, 0);
}

// The first key of a label: only the labels that begin with it stay. Any
// key that begins none cancels.
static Status goto_word_first_key(const CommandContext *cc, Key key) {
    Editor *ed = cc->ed;
    u32 ch = command_key_char(key);
    if (ch == 0 || ch >= 0x80) return CX_OK;
    ed->jump_label_count = jump_label_keep_first(ed->jump_labels, ed->jump_label_count, (u8)ch);
    if (ed->jump_label_count == 0) return CX_OK;
    ed->jump_label_first = (u8)ch;
    ed->next_key = goto_word_second_key;
    return CX_OK;
}

bool command_awaits_jump_label(const Editor *ed) {
    return ed->next_key == goto_word_first_key || ed->next_key == goto_word_second_key;
}

// Labels the words that begin in the window being edited, nearest the cursor
// first, and waits for the two keys of one.
static Status cmd_goto_word(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Rope text = cc->doc->text;
    LayoutRect area = editor_window_area(ed, cc->window);
    TextColumns cols = editor_columns(ed);
    isize *starts = ARENA_ARRAY(cc->scratch, isize, GOTO_WORD_CANDIDATES_MAX);
    isize from, to, count, kept = 0, i;
    if (!starts) return CX_ERR_OOM;
    view_visible_range(cc->view, cc->doc, area.width, area.height, cols, ed->soft_wrap, &from,
                       &to);
    count = motion_word_starts(text, from, to, false, starts, GOTO_WORD_CANDIDATES_MAX);
    for (i = 0; i < count; i++) {
        isize first = text_next_grapheme(text, starts[i]);
        if ((motion_word_end(text, starts[i], false) > first ||
             text_cluster_columns(text, starts[i], first, 0, cols) >= 2) &&
            view_label_fits(cc->view, cc->doc, starts[i], 2, area.width, area.height, cols,
                            ed->soft_wrap)) {
            starts[kept++] = starts[i];
        }
    }
    ed->jump_label_count =
        jump_label_assign(starts, kept, cursor_pos(text, selection_primary(&cc->doc->selection)),
                          ed->jump_label_alphabet, ed->jump_labels);
    if (ed->jump_label_count == 0) {
        editor_message(ed, false, "No word on screen to jump to");
        return CX_OK;
    }
    ed->next_key = goto_word_first_key;
    return CX_OK;
}

// --- Flash jump: s -------------------------------------------------------------

static bool flash_has_capital(Str query) {
    isize at = 0;
    while (at < query.len) {
        Utf8Decoded d = utf8_decode(query, at);
        at += d.len;
        if (d.valid && text_to_lower(d.codepoint) != d.codepoint) return true;
    }
    return false;
}

static void flash_clear(Editor *ed) {
    ed->flash_query_len = 0;
    ed->jump_label_count = 0;
    ed->flash_nearest = -1;
}

static Status flash_jump_to(const CommandContext *cc, isize target) {
    Range r = cursor_move(cc->doc->text, selection_primary(&cc->doc->selection), target,
                          extending(cc->ed));
    TRY(editor_record_jump(cc->ed));
    return editor_select(cc->ed, &r, 1, 0);
}

Status command_flash_prepare(Editor *ed, Regex *out_search) {
    ArenaMark mark = arena_mark(ed->scratch);
    Rope text = ed->doc->text;
    LayoutRect area = editor_window_area(ed, ed->window);
    TextColumns cols = editor_columns(ed);
    Str query = {ed->flash_query, ed->flash_query_len};
    StrBuf escaped;
    Regex re = {0};
    RegexScan scan;
    JumpMatch *matches;
    isize from = 0, to = 0, at, count = 0, last_label_pos = -1, cursor, nearest;
    bool caseless, more = true;
    Status st = CX_OK;

    if (out_search) *out_search = (Regex){0};
    ed->jump_label_count = 0;
    ed->flash_nearest = -1;
    if (query.len == 0) return CX_OK;

    strbuf_init(&escaped, ed->scratch);
    st = regex_escape(&escaped, query);
    if (st != CX_OK) goto done;
    st = regex_compile(strbuf_str(&escaped), ed->search_smart_case ? REGEX_SMART_CASE : 0, &re,
                       NULL);
    if (st != CX_OK) goto done;
    caseless = ed->search_smart_case && !flash_has_capital(query);
    view_visible_range(ed->view, ed->doc, area.width, area.height, cols, ed->soft_wrap, &from, &to);
    matches = ARENA_ARRAY(ed->scratch, JumpMatch, GOTO_WORD_CANDIDATES_MAX);
    if (!matches) {
        st = CX_ERR_OOM;
        goto done;
    }
    regex_scan_init(&scan, &re, ed->scratch, text, REGEX_SCAN_WINDOW);
    at = from;
    while (at < to && count < GOTO_WORD_CANDIDATES_MAX) {
        isize start = 0, end = 0, line_end, after_pos, label_pos = -1;
        u8 next = 0;
        st = regex_scan_find(&scan, from, to, at, &more, &start, &end);
        if (st != CX_OK || !more) break;
        if (end < text.len) {
            Utf8Decoded d = text_codepoint_at(text, end);
            if (d.valid && d.codepoint > ' ' && d.codepoint < 0x7F) next = (u8)d.codepoint;
        }
        line_end = text_line_end(text, start);
        if (end >= line_end) {
            after_pos = line_end;
        } else {
            isize cl = text_cluster_start(text, end);
            after_pos = cl < end ? num_min(text_next_grapheme(text, cl), line_end) : end;
        }
        if (after_pos > last_label_pos &&
            view_label_fits(ed->view, ed->doc, after_pos, 1, area.width, area.height, cols,
                            ed->soft_wrap)) {
            label_pos = after_pos;
        } else if (start > last_label_pos &&
                   view_label_fits(ed->view, ed->doc, start, 1, area.width, area.height, cols,
                                   ed->soft_wrap)) {
            label_pos = start;
        }
        if (label_pos >= 0) last_label_pos = label_pos;
        matches[count++] = (JumpMatch){start, label_pos, next};
        at = end > start ? end : end + 1;
    }
    if (st == CX_ERR_BUSY) st = CX_OK;
    if (st != CX_OK) goto done;
    cursor = cursor_pos(text, selection_primary(&ed->doc->selection));
    nearest = jump_label_nearest_match(matches, count, cursor);
    ed->flash_nearest = nearest >= 0 ? matches[nearest].pos : -1;
    ed->jump_label_count =
        jump_label_assign_matches(matches, count, cursor, ed->jump_label_alphabet, caseless,
                                  ed->jump_labels, ed->flash_targets);
    if (out_search) {
        *out_search = re;
        re = (Regex){0};
    }
done:
    regex_destroy(&re);
    arena_rewind(mark);
    return st;
}

static Status flash_next_key(const CommandContext *cc, Key key) {
    Editor *ed = cc->ed;
    u32 ch;
    isize target = 0;

    if (key_eq(key, key_new(KEY_ESC, 0)) || (key.mods == KEY_MOD_CTRL && key.code == 'c')) {
        flash_clear(ed);
        return CX_OK;
    }
    if (key_eq(key, key_new(KEY_BACKSPACE, 0)) ||
        (key.mods == KEY_MOD_SHIFT && key.code == KEY_BACKSPACE) ||
        (key.mods == KEY_MOD_CTRL && key.code == 'h')) {
        bool certain = false;
        if (ed->flash_query_len == 0) {
            flash_clear(ed);
            return CX_OK;
        }
        ed->flash_query_len = grapheme_prev_checked(
            (Str){ed->flash_query, ed->flash_query_len}, ed->flash_query_len, &certain);
        TRY(command_flash_prepare(ed, NULL));
        ed->next_key = flash_next_key;
        return CX_OK;
    }
    if (key_eq(key, key_new(KEY_ENTER, 0))) {
        if (ed->flash_query_len == 0) {
            Str plain;
            TRY(search_plain_pattern(cc->scratch, search_last_pattern(ed), 0, &plain));
            if (plain.len > 0) {
                isize take = plain.len;
                if (take > EDITOR_FLASH_QUERY_MAX) {
                    take = EDITOR_FLASH_QUERY_MAX;
                    while (take > 0 && (plain.ptr[take] & 0xC0) == 0x80) take--;
                }
                if (take > 0) {
                    memcpy(ed->flash_query, plain.ptr, (usize)take);
                    ed->flash_query_len = take;
                    TRY(command_flash_prepare(ed, NULL));
                    ed->next_key = flash_next_key;
                    return CX_OK;
                }
            }
        }
        target = ed->flash_query_len > 0 ? ed->flash_nearest : -1;
        flash_clear(ed);
        return target >= 0 ? flash_jump_to(cc, target) : CX_OK;
    }
    ch = command_key_char(key);
    if (ch != 0 && ch != '\n') {
        u8 encoded[UTF8_MAX_BYTES];
        isize len = 0;
        if (ed->flash_query_len > 0 && ch < 0x80 &&
            jump_label_find_one(ed->jump_labels, ed->flash_targets, ed->jump_label_count, (u8)ch,
                                &target)) {
            flash_clear(ed);
            return flash_jump_to(cc, target);
        }
        TRY(utf8_encode(ch, encoded, &len));
        if (ed->flash_query_len + len <= EDITOR_FLASH_QUERY_MAX) {
            memcpy(ed->flash_query + ed->flash_query_len, encoded, (usize)len);
            ed->flash_query_len += len;
            TRY(command_flash_prepare(ed, NULL));
        }
        ed->next_key = flash_next_key;
        return CX_OK;
    }
    flash_clear(ed);
    return CX_OK;
}

bool command_awaits_flash(const Editor *ed) {
    return ed->next_key == flash_next_key;
}

static Status cmd_flash(const CommandContext *cc) {
    flash_clear(cc->ed);
    cc->ed->next_key = flash_next_key;
    return CX_OK;
}

// --- Matching bracket ---------------------------------------------------------

// The partner of the bracket under the cursor; off a bracket, the closing one of the
// innermost pair around it. The cursor stays where it is if there is none. Pairs are
// found from the syntax tree if it is up to date (syntax_pair).
static isize target_matching_bracket(const CommandContext *cc, Rope text, isize c) {
    isize partner, pair_open, pair_close;
    u32 open, close;
    const Syntax *syntax = &cc->doc->syntax;
    if (c >= text.len) return c;
    if (syntax_matching_bracket(syntax, text, c, 0, text.len, &partner)) return partner;
    if (textobject_delimiters(rope_byte_at(text, c), &open, &close) && open != close) return c;
    if (syntax_pair(syntax, text, c, text_next_grapheme(text, c), 0, 0, &pair_open, &pair_close)) {
        return pair_close;
    }
    return c;
}

static Status cmd_match_brackets(const CommandContext *cc) {
    return move_cursors(cc, target_matching_bracket);
}

// ---------------------------------------------------------------------------
// Scrolling
// ---------------------------------------------------------------------------

// Scrolls the view by `lines` rows and takes the cursors along.
static Status page(const CommandContext *cc, isize lines) {
    view_scroll(cc->view, cc->doc, lines, editor_window_area(cc->ed, cc->window).width,
                editor_columns(cc->ed), cc->ed->soft_wrap);
    return move_vertically(cc, screen_rows(cc, lines));
}

static isize page_size(const CommandContext *cc) {
    i32 height = window_rows(cc);
    return height > 1 ? height : 1;
}

static isize half_page_size(const CommandContext *cc) {
    i32 half = window_rows(cc) / 2;
    return half > 1 ? half : 1;
}

static Status cmd_page_down(const CommandContext *cc) {
    return page(cc, page_size(cc) * count_or_one(cc));
}
static Status cmd_page_up(const CommandContext *cc) {
    return page(cc, -page_size(cc) * count_or_one(cc));
}
static Status cmd_half_page_down(const CommandContext *cc) {
    return page(cc, half_page_size(cc) * count_or_one(cc));
}
static Status cmd_half_page_up(const CommandContext *cc) {
    return page(cc, -half_page_size(cc) * count_or_one(cc));
}

// Where the primary cursor's character is.
static isize primary_cursor(const CommandContext *cc) {
    return cursor_pos(cc->doc->text, selection_primary(&cc->doc->selection));
}

// Scrolls the view so that the primary cursor is `row` rows from its top.
static Status align_view(const CommandContext *cc, isize row) {
    view_align(cc->view, cc->doc, primary_cursor(cc), row,
               editor_window_area(cc->ed, cc->window).width, editor_columns(cc->ed),
               cc->ed->soft_wrap);
    return CX_OK;
}

static Status cmd_align_view_center(const CommandContext *cc) {
    return align_view(cc, window_rows(cc) / 2);
}
static Status cmd_align_view_top(const CommandContext *cc) { return align_view(cc, 0); }
static Status cmd_align_view_bottom(const CommandContext *cc) {
    return align_view(cc, window_rows(cc) - 1);
}

static Status cmd_align_view_middle(const CommandContext *cc) {
    view_center_column(cc->view, cc->doc, primary_cursor(cc),
                       editor_window_area(cc->ed, cc->window).width, editor_columns(cc->ed));
    return CX_OK;
}

// Scrolls the view without moving the cursor, unless that would leave the
// cursor nearer the top or bottom row than it is kept (view_scroll_to),
// in which case it is brought back to that distance. Under soft wrap the
// rows are screen rows.
static Status scroll_view(const CommandContext *cc, isize lines) {
    const Editor *ed = cc->ed;
    Rope text = cc->doc->text;
    i32 width = editor_window_area(ed, cc->window).width;
    TextColumns cols = editor_columns(ed);
    isize height = window_rows(cc), margin = view_margin(window_rows(cc), ed->scrolloff), row;
    LinesArg by = screen_rows(cc, 0);
    view_scroll(cc->view, cc->doc, lines, width, cols, ed->soft_wrap);
    row = view_row_of(cc->view, cc->doc, primary_cursor(cc), text.len + 1, width, cols,
                      ed->soft_wrap);
    if (row < margin && window_row_start(cc, 0) > 0) by.lines = margin - row;
    if (row >= 0 && view_row_of(cc->view, cc->doc, text.len, row + margin, width, cols,
                                ed->soft_wrap) > height - 1) {
        by.lines = height - 1 - margin - row;
    }
    if (by.lines == 0) return CX_OK;
    editor_forget_insert_selection(cc->ed);
    return map_ranges(cc, lines_range, &by);
}

static Status cmd_scroll_down(const CommandContext *cc) { return scroll_view(cc, count_or_one(cc)); }
static Status cmd_scroll_up(const CommandContext *cc) { return scroll_view(cc, -count_or_one(cc)); }

static Status cmd_toggle_soft_wrap(const CommandContext *cc) {
    Editor *ed = cc->ed;
    ed->soft_wrap = !ed->soft_wrap;
    editor_message(ed, false, "soft-wrap = %s", ed->soft_wrap ? "true" : "false");
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Selection
// ---------------------------------------------------------------------------

static Range range_collapse(const CommandContext *cc, Rope text, Range r, const void *arg) {
    (void)arg;
    (void)cc;
    return cursor_move(text, r, cursor_pos(text, r), false);
}

static Range range_flip(const CommandContext *cc, Rope text, Range r, const void *arg) {
    (void)arg;
    (void)cc;
    (void)text;
    return range_new(r.head, r.anchor);
}

static Range range_forward(const CommandContext *cc, Rope text, Range r, const void *arg) {
    (void)arg;
    (void)cc;
    (void)text;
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
static Range range_extend_line(const CommandContext *cc, Rope text, Range r, const void *arg) {
    isize from = range_from(r), to = range_to(r), n = count_or_one(cc), i;
    Range lines = whole_lines(text, range_new(from, to));
    (void)arg;
    // Reaching the line bounds counts as the first step.
    if (range_from(lines) != from || range_to(lines) != to) n--;
    for (i = 0; i < n; i++) lines.head = text_next_line_start(text, lines.head);
    return lines;
}

static Range range_to_line_bounds(const CommandContext *cc, Rope text, Range r, const void *arg) {
    (void)arg;
    (void)cc;
    return whole_lines(text, r);
}

// The whole lines that lie inside the range; the range itself if there are
// none.
static Range range_shrink_to_lines(const CommandContext *cc, Rope text, Range r, const void *arg) {
    isize from = range_from(r), to = range_to(r);
    isize first = text_line_start(text, from) == from ? from : text_next_line_start(text, from);
    isize last = to == text.len || text_line_start(text, to) == to ? to : text_line_start(text, to);
    (void)arg;
    (void)cc;
    if (first >= last) return r;
    return range_is_forward(r) ? range_new(first, last) : range_new(last, first);
}

static Status cmd_collapse_selection(const CommandContext *cc) {
    return map_ranges(cc, range_collapse, NULL);
}
static Status cmd_flip_selections(const CommandContext *cc) {
    return map_ranges(cc, range_flip, NULL);
}
static Status cmd_ensure_selections_forward(const CommandContext *cc) {
    return map_ranges(cc, range_forward, NULL);
}
static Status cmd_extend_line_below(const CommandContext *cc) {
    return map_ranges(cc, range_extend_line, NULL);
}
static Status cmd_extend_to_line_bounds(const CommandContext *cc) {
    return map_ranges(cc, range_to_line_bounds, NULL);
}
static Status cmd_shrink_to_line_bounds(const CommandContext *cc) {
    return map_ranges(cc, range_shrink_to_lines, NULL);
}

static Status cmd_select_all(const CommandContext *cc) {
    Range all = range_new(0, cc->doc->text.len);
    return editor_select(cc->ed, &all, 1, 0);
}

static Status cmd_keep_primary_selection(const CommandContext *cc) {
    Range primary = selection_primary(&cc->doc->selection);
    return editor_select(cc->ed, &primary, 1, 0);
}

static Status cmd_remove_primary_selection(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Range *ranges;
    isize i, n = 0;
    if (sel->len < 2) {
        editor_message(cc->ed, true, "No selections remaining");
        return CX_OK;
    }
    ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        if (i != sel->primary) ranges[n++] = sel->items[i];
    }
    return editor_select(cc->ed, ranges, n, sel->primary < n ? sel->primary : n - 1);
}

static Status rotate_primary(const CommandContext *cc, isize by) {
    const Selection *sel = &cc->doc->selection;
    isize primary = ((sel->primary + by) % sel->len + sel->len) % sel->len;
    return editor_select(cc->ed, sel->items, sel->len, primary);
}

static Status cmd_rotate_selections_forward(const CommandContext *cc) {
    return rotate_primary(cc, count_or_one(cc));
}
static Status cmd_rotate_selections_backward(const CommandContext *cc) {
    return rotate_primary(cc, -count_or_one(cc));
}

static Status cmd_merge_selections(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Range all = range_new(range_from(sel->items[0]), range_to(sel->items[sel->len - 1]));
    return editor_select(cc->ed, &all, 1, 0);
}

// Selections that touch or overlap become one; the others stay as they are.
static Status cmd_merge_consecutive_selections(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Range *ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
    isize i, n = 0, primary = 0;
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        if (n > 0 && range_to(ranges[n - 1]) >= range_from(r)) {
            ranges[n - 1] = range_new(range_from(ranges[n - 1]), range_to(r));
        } else {
            ranges[n++] = r;
        }
        if (i == sel->primary) primary = n - 1;
    }
    return editor_select(cc->ed, ranges, n, primary);
}

// Moves the text of each selection to the selection `by` places on (back, if
// negative), going round the end; each selection then holds the text moved
// into it.
static Status rotate_contents(const CommandContext *cc, isize by) {
    const Selection *sel = &cc->doc->selection;
    TextEdit *edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    Str *texts = ARENA_ARRAY(cc->scratch, Str, sel->len);
    isize i;
    if (!edits || !texts) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        TRY(rope_copy_str(cc->scratch, cc->doc->text, range_from(sel->items[i]),
                          range_to(sel->items[i]), &texts[i]));
    }
    for (i = 0; i < sel->len; i++) {
        isize from = ((i - by) % sel->len + sel->len) % sel->len;
        edits[i] = (TextEdit){range_from(sel->items[i]), range_to(sel->items[i]), texts[from]};
    }
    return apply_edits_reselect(cc->ed, edits, sel->len, sel->primary);
}

static Status cmd_rotate_selection_contents_forward(const CommandContext *cc) {
    return rotate_contents(cc, count_or_one(cc));
}
static Status cmd_rotate_selection_contents_backward(const CommandContext *cc) {
    return rotate_contents(cc, -count_or_one(cc));
}

// Puts spaces before selections so that they start in the same column: the
// first selection on each line with the first on the others, then the
// second with the second, and so on. Columns are display columns, counted
// with the spaces already put before a selection on its line.
static Status cmd_align_selections(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    isize *line = ARENA_ARRAY(cc->scratch, isize, sel->len);
    isize *column = ARENA_ARRAY(cc->scratch, isize, sel->len);
    isize *place = ARENA_ARRAY(cc->scratch, isize, sel->len); // which on its line, from 0
    isize *pad = ARENA_ARRAY(cc->scratch, isize, sel->len);
    TextEdit *edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    isize i, k, n = 0, places = 0;
    if (!line || !column || !place || !pad || !edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        line[i] = rope_byte_to_line(text, range_from(r));
        if (rope_byte_to_line(text, last_char(text, r)) != line[i]) {
            editor_message(cc->ed, true, "Only selections within one line can be aligned");
            return CX_OK;
        }
        column[i] = document_column(cc->doc, range_from(r), editor_columns(cc->ed));
        place[i] = i > 0 && line[i - 1] == line[i] ? place[i - 1] + 1 : 0;
        places = num_max(places, place[i] + 1);
    }
    for (k = 0; k < places; k++) {
        isize target = 0;
        for (i = 0; i < sel->len; i++) {
            if (place[i] == k) target = num_max(target, column[i]);
        }
        for (i = 0; i < sel->len; i++) {
            isize j;
            if (place[i] != k) continue;
            pad[i] = target - column[i];
            for (j = i; j < sel->len && line[j] == line[i]; j++) column[j] += pad[i];
        }
    }
    for (i = 0; i < sel->len; i++) {
        isize at = range_from(sel->items[i]);
        if (pad[i] == 0) continue;
        edits[n] = (TextEdit){at, at, {0}};
        TRY(str_repeat(cc->scratch, S(" "), pad[i], &edits[n].text));
        n++;
    }
    return apply_edits(cc->ed, edits, n);
}

// One selection per line of each selection, without the line breaks.
static Status cmd_split_selection_on_newline(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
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
                TRY(ARRAY_PUSH(cc->scratch, &out, &piece));
            }
            if (end >= to) break;
            pos = text_next_line_start(text, end);
        }
    }
    if (out.len == 0) return CX_OK;
    return editor_select(cc->ed, out.items, out.len, primary < out.len ? primary : out.len - 1);
}

// Selections without the blank space and line breaks at their ends; those
// that are nothing else are dropped.
static Status cmd_trim_selections(const CommandContext *cc) {
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    Range *ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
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
    if (n == 0) return map_ranges(cc, range_collapse, NULL); // nothing but blanks anywhere
    return editor_select(cc->ed, ranges, n, primary < n ? primary : n - 1);
}

// Adds, for each selection, a copy at the same columns on the next line
// that is long enough to hold it (or the previous one); with a count, that
// many copies, each beyond the one before. The last copy of the primary
// selection becomes the primary.
static Status copy_selection_on_line(const CommandContext *cc, isize direction) {
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    ARRAY_OF(Range) out = {0};
    isize i, primary = sel->primary, copies = count_or_one(cc);
    TextColumns cols = editor_columns(cc->ed);

    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        isize first = range_from(r), last = last_char(text, r);
        isize first_line = rope_byte_to_line(text, first);
        isize last_line = rope_byte_to_line(text, last);
        isize first_column = document_column(cc->doc, first, cols);
        isize last_column = document_column(cc->doc, last, cols);
        isize step, made = 0;
        TRY(ARRAY_PUSH(cc->scratch, &out, &r));
        for (step = last_line - first_line + 1; made < copies; step++) {
            isize f_line = first_line + direction * step, l_line = last_line + direction * step;
            isize f, l;
            if (f_line < 0 || l_line < 0 || f_line > text.newlines || l_line > text.newlines) break;
            f = text_at_column(text, rope_line_to_byte(text, f_line), first_column, cols);
            l = text_at_column(text, rope_line_to_byte(text, l_line), last_column, cols);
            // Only a line that reaches both columns can hold the copy.
            if (text_column_at(text, f, cols) != first_column ||
                text_column_at(text, l, cols) != last_column) {
                continue;
            }
            {
                Range copy = range_is_forward(r) ? range_new(f, text_next_grapheme(text, l))
                                                 : range_new(text_next_grapheme(text, l), f);
                if (i == sel->primary) primary = out.len;
                TRY(ARRAY_PUSH(cc->scratch, &out, &copy));
            }
            made++;
            step += last_line - first_line;
        }
    }
    return editor_select(cc->ed, out.items, out.len, primary);
}

static Status cmd_copy_selection_on_next_line(const CommandContext *cc) {
    return copy_selection_on_line(cc, 1);
}
static Status cmd_copy_selection_on_prev_line(const CommandContext *cc) {
    return copy_selection_on_line(cc, -1);
}

static Status cmd_select_mode(const CommandContext *cc) {
    set_mode(cc->ed, cc->ed->mode == MODE_SELECT ? MODE_NORMAL : MODE_SELECT);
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

static Range insert_point_range(const CommandContext *cc, Rope text, Range r, const void *arg) {
    isize at = range_from(r);
    (void)cc;
    switch (*(const InsertAt *)arg) {
    case INSERT_BEFORE: break;
    case INSERT_AFTER: at = range_to(r); break;
    case INSERT_FIRST_NONBLANK: at = text_indent_end(text, cursor_pos(text, r)); break;
    case INSERT_LINE_END: at = text_line_end(text, cursor_pos(text, r)); break;
    case INSERT_LINE_START: at = text_line_start(text, cursor_pos(text, r)); break;
    }
    return range_point(at);
}

// Places a bar cursor for each range, at the place `at` names, and enters insert mode. Before
// or after the selection, the selection is kept for leaving insert mode (cmd_normal_mode).
static Status enter_insert(const CommandContext *cc, InsertAt at) {
    Editor *ed = cc->ed;
    editor_forget_insert_selection(ed);
    if (at == INSERT_BEFORE || at == INSERT_AFTER) {
        TRY(document_park_selection(cc->doc, &ed->insert_kept));
        ed->insert_kept_doc = cc->doc;
        ed->insert_kept_after = at == INSERT_AFTER;
    }
    TRY(map_ranges(cc, insert_point_range, &at));
    set_mode(cc->ed, MODE_INSERT);
    return CX_OK;
}

static Status cmd_insert_mode(const CommandContext *cc) { return enter_insert(cc, INSERT_BEFORE); }
static Status cmd_append_mode(const CommandContext *cc) { return enter_insert(cc, INSERT_AFTER); }
static Status cmd_insert_at_line_start(const CommandContext *cc) {
    return enter_insert(cc, INSERT_FIRST_NONBLANK);
}
static Status cmd_append_at_line_end(const CommandContext *cc) {
    return enter_insert(cc, INSERT_LINE_END);
}

// Escape. In normal and select mode with a count or a register given, it
// drops those and does nothing else. Otherwise it returns to normal mode,
// and from normal or select mode it drops the selection (each one shrinks
// to its cursor); in normal mode it also hides the search matches until the
// next search. The count typed is used up at once, so that a later step of
// the same binding has none. Leaving a stay in insert mode that `i`
// or `a` began puts back the selection it began from, if it is still kept
// (Editor.insert_kept): after `i` with the cursor at its start, after `a`
// grown by what was typed, so that the cursor is on the last character
// typed and another `a` goes on from there.
static Status cmd_normal_mode(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Selection *sel = &cc->doc->selection, *kept = &ed->insert_kept.selection;
    Mode left = ed->mode;
    Status st = CX_OK;
    if ((left == MODE_NORMAL || left == MODE_SELECT) && (ed->count > 0 || ed->register_name)) {
        ed->count = 0;
        ed->register_name = 0;
        return CX_OK;
    }
    set_mode(ed, MODE_NORMAL);
    ed->count = 0;
    if (left == MODE_NORMAL || left == MODE_SELECT) {
        if (left == MODE_NORMAL) ed->search_hidden = true;
        return map_ranges(cc, range_collapse, NULL);
    }
    if (left == MODE_INSERT && ed->insert_kept_doc == cc->doc && kept->len == sel->len) {
        Range *ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
        isize i;
        for (i = 0; ranges && i < sel->len; i++) {
            Range k = kept->items[i];
            ranges[i] = range_new(ed->insert_kept_after ? range_from(k) : range_to(k),
                                  sel->items[i].head);
        }
        st = ranges ? editor_select(ed, ranges, sel->len, sel->primary) : CX_ERR_OOM;
    }
    editor_forget_insert_selection(ed);
    return st;
}

// --- The command line -----------------------------------------------------------

// Closes the command line without running it.
static Status prompt_cancel(Editor *ed) {
    line_edit_clear(&ed->prompt);
    set_mode(ed, ed->prompt_return);
    return prompt_kind_previews(ed->prompt_kind) ? search_prompt_cancel(ed) : CX_OK;
}

static Status cmd_prompt_cancel(const CommandContext *cc) { return prompt_cancel(cc->ed); }

// Opens the command line for `kind` of input. From a command line already
// open (a key bound there by the user), that one is abandoned first.
static Status open_prompt(Editor *ed, PromptKind kind) {
    if (ed->mode == MODE_PROMPT) TRY(prompt_cancel(ed));
    ed->prompt_return = ed->mode;
    line_edit_clear(&ed->prompt);
    ed->prompt_kind = kind;
    ed->prompt_generation++;
    ed->prompt_recalled = 0;
    ed->complete_count = 0;
    set_mode(ed, MODE_PROMPT);
    return prompt_kind_previews(kind) ? search_prompt_begin(ed) : CX_OK;
}

Status command_open_prompt(Editor *ed, PromptKind kind, Str text) {
    TRY(open_prompt(ed, kind));
    editor_input_insert(ed, text);
    return CX_OK;
}

Status command_open_plugin_prompt(Editor *ed, Str label, Str initial,
                                  Status (*accept)(Editor *, Str, void *), void *user) {
    isize take = num_min(label.len, (isize)sizeof ed->plugin_prompt_label - 1);
    if (take > 0) memcpy(ed->plugin_prompt_label, label.ptr, (usize)take);
    ed->plugin_prompt_label[take] = '\0';
    ed->plugin_prompt_accept = accept;
    ed->plugin_prompt_user = user;
    return command_open_prompt(ed, PROMPT_PLUGIN, initial);
}

static Status cmd_command_mode(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_COMMAND);
}
static Status cmd_search(const CommandContext *cc) { return open_prompt(cc->ed, PROMPT_SEARCH); }
static Status cmd_rsearch(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SEARCH_BACKWARD);
}
static Status cmd_select_regex(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SELECT);
}
static Status cmd_split_selection(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SPLIT);
}
static Status cmd_keep_selections(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_KEEP);
}
static Status cmd_remove_selections(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_REMOVE);
}
static Status cmd_global_search(const CommandContext *cc) {
    return global_search_open(cc->ed, false);
}
static Status cmd_global_search_in_current_directory(const CommandContext *cc) {
    return global_search_open(cc->ed, true);
}
static Status cmd_shell_pipe(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SHELL_PIPE);
}
static Status cmd_shell_pipe_to(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SHELL_PIPE_TO);
}
static Status cmd_shell_insert_output(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SHELL_INSERT_OUTPUT);
}
static Status cmd_shell_append_output(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SHELL_APPEND_OUTPUT);
}
static Status cmd_shell_keep_pipe(const CommandContext *cc) {
    return open_prompt(cc->ed, PROMPT_SHELL_KEEP);
}

// Runs the line, which is kept in its kind's history first.
static Status cmd_prompt_accept(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Str line = line_edit_text(&ed->prompt);
    line_history_add(&ed->prompt_history[prompt_kind_history(ed->prompt_kind)], line);
    set_mode(ed, ed->prompt_return);
    switch (ed->prompt_kind) {
    case PROMPT_COMMAND: return typed_command_run(ed, line);
    case PROMPT_GLOBAL_SEARCH:
    case PROMPT_GLOBAL_SEARCH_HERE: return CX_OK;
    case PROMPT_RENAME: return language_servers_rename(ed, line);
    case PROMPT_SHELL_PIPE: return shell_run(ed, SHELL_REPLACE, line);
    case PROMPT_SHELL_PIPE_TO: return shell_run(ed, SHELL_IGNORE, line);
    case PROMPT_SHELL_INSERT_OUTPUT: return shell_run(ed, SHELL_INSERT, line);
    case PROMPT_SHELL_APPEND_OUTPUT: return shell_run(ed, SHELL_APPEND, line);
    case PROMPT_SHELL_KEEP: return shell_run(ed, SHELL_KEEP, line);
    case PROMPT_PLUGIN: {
        Status (*accept)(Editor *, Str, void *) = ed->plugin_prompt_accept;
        void *user = ed->plugin_prompt_user;
        ed->plugin_prompt_accept = NULL;
        ed->plugin_prompt_user = NULL;
        return accept ? accept(ed, line, user) : CX_OK;
    }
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

static Status cmd_goto_next_buffer(const CommandContext *cc) {
    TRY(editor_record_jump(cc->ed));
    return editor_step_buffer(cc->ed, count_or_one(cc));
}

static Status cmd_goto_previous_buffer(const CommandContext *cc) {
    TRY(editor_record_jump(cc->ed));
    return editor_step_buffer(cc->ed, -count_or_one(cc));
}

// --- Jumps -----------------------------------------------------------------------

static Status cmd_jump_backward(const CommandContext *cc) {
    return editor_jump(cc->ed, false, count_or_one(cc));
}
static Status cmd_jump_forward(const CommandContext *cc) {
    return editor_jump(cc->ed, true, count_or_one(cc));
}

// To where the change that made the text what it is happened: the last
// character it put in, or where it took text out. The cursors become that
// one, or in select mode the primary is extended there.
static Status cmd_goto_last_modification(const CommandContext *cc) {
    const History *h = &cc->doc->history;
    Rope text = cc->doc->text;
    Range to;
    isize from, end;
    if (!changeset_last_change(&h->items[h->current].forward, &from, &end)) {
        editor_message(cc->ed, false, "No changes to go to");
        return CX_OK;
    }
    TRY(editor_record_jump(cc->ed));
    to = cursor_move(text, selection_primary(&cc->doc->selection),
                     end > from ? text_prev_grapheme(text, end) : from, extending(cc->ed));
    return editor_select(cc->ed, &to, 1, 0);
}

static Status cmd_save_selection(const CommandContext *cc) {
    TRY(editor_record_jump(cc->ed));
    editor_message(cc->ed, false, "Selection saved to the jump list");
    return CX_OK;
}

static Status cmd_goto_last_accessed_file(const CommandContext *cc) {
    if (!cc->window->last_buffer) {
        editor_message(cc->ed, true, "No other buffer has been shown");
        return CX_OK;
    }
    TRY(editor_record_jump(cc->ed));
    return editor_show_buffer(cc->ed, cc->window->last_buffer);
}

static Status cmd_goto_last_modified_buffer(const CommandContext *cc) {
    Buffer *b = editor_last_modified_buffer(cc->ed);
    if (!b) {
        editor_message(cc->ed, true, "No other buffer has been modified");
        return CX_OK;
    }
    TRY(editor_record_jump(cc->ed));
    return editor_show_buffer(cc->ed, b);
}

// Makes the next key prefix typed sticky: while it is up, the keys under it
// run one command after another without the prefix being typed again, until
// a key that is not bound under it, which leaves it and is then pressed as
// usual. Meant to be followed by the prefix, as a macro
// in the configuration: ["sticky_prefix", "@g"].
static Status cmd_sticky_prefix(const CommandContext *cc) {
    cc->ed->sticky_arm = true;
    return CX_OK;
}

// Enters the view keys' sticky mode: the prefix is found as that of the keys
// that centre the view, wherever they are bound.
static Status cmd_sticky_view_mode(const CommandContext *cc) {
    Editor *ed = cc->ed;
    Key keys[KEYMAP_MAX_SEQUENCE];
    StrBuf found;
    isize count, i, centre = command_find(S("align_view_center"));
    i32 state = 0, ignored;
    Str bad;

    ASSERT(centre >= 0);
    strbuf_init(&found, cc->scratch);
    TRY(keymap_keys_of(&ed->keymaps[ed->mode], (i32)centre, 1, &found));
    if (found.len > 0) {
        TRY(key_parse_sequence(strbuf_str(&found), 0, keys, KEYMAP_MAX_SEQUENCE, &count, &bad));
    } else {
        count = 0;
    }
    for (i = 0; i + 1 < count; i++) {
        if (keymap_step(&ed->keymaps[ed->mode], &state, keys[i], &ignored) != KEYMAP_PENDING) {
            count = 0;
        }
    }
    if (count < 2) {
        editor_message(ed, true, "The view keys have no prefix to stay in");
        return CX_OK;
    }
    ed->sticky_state = state;
    ed->sticky_count = (i32)(count - 1);
    memcpy(ed->sticky_keys, keys, (usize)(count - 1) * sizeof(Key));
    return CX_OK;
}

// --- Search ----------------------------------------------------------------------

static Status cmd_search_next(const CommandContext *cc) {
    return search_next(cc->ed, true, extending(cc->ed), count_or_one(cc));
}

static Status cmd_search_prev(const CommandContext *cc) {
    return search_next(cc->ed, false, extending(cc->ed), count_or_one(cc));
}

static Status cmd_search_selection(const CommandContext *cc) {
    return search_use_selection(cc->ed, false);
}
static Status cmd_search_selection_words(const CommandContext *cc) {
    return search_use_selection(cc->ed, true);
}

// Removes the character before the cursor; backing out of an empty line
// leaves it.
static Status cmd_prompt_delete_char(const CommandContext *cc) {
    if (cc->ed->prompt.len == 0) return prompt_cancel(cc->ed);
    line_edit_delete(&cc->ed->prompt, LINE_EDIT_CLUSTER_BACK);
    return CX_OK;
}

static Status cmd_prompt_clear(const CommandContext *cc) {
    line_edit_clear(&cc->ed->prompt);
    return CX_OK;
}

// Shows the line entered `by` places older (positive) or newer than the one
// shown, from the history of this kind of line. Past the newest is the line
// that was being typed, as it was left; past either end nothing changes.
static Status prompt_recall(Editor *ed, isize by) {
    const LineHistory *h = &ed->prompt_history[prompt_kind_history(ed->prompt_kind)];
    isize to = ed->prompt_recalled + by;
    Str line;
    if (to < 0 || to > h->count) return CX_OK;
    if (ed->prompt_recalled == 0) {
        memcpy(ed->prompt_draft, ed->prompt.buf, (usize)ed->prompt.len);
        ed->prompt_draft_len = ed->prompt.len;
    }
    line = to == 0 ? (Str){ed->prompt_draft, ed->prompt_draft_len}
                   : line_history_get(h, h->count - to);
    ed->prompt_recalled = to;
    return line_edit_replace(&ed->prompt, 0, ed->prompt.len, line);
}

static Status cmd_prompt_history_older(const CommandContext *cc) {
    return prompt_recall(cc->ed, 1);
}
static Status cmd_prompt_history_newer(const CommandContext *cc) {
    return prompt_recall(cc->ed, -1);
}

static int by_str(const void *a, const void *b, void *ctx) {
    (void)ctx;
    return str_compare(*(const Str *)a, *(const Str *)b);
}

// Works out, into the `complete_*` fields, what tab offers for the command
// line as it stands, from its start to the cursor. In the first word: the
// names and aliases of the typed commands, and the names of the registered
// commands (each name once), that start as it does. In the
// argument of a command that takes a file: the entries of the directory it
// names whose names start as its last step does, a directory's with "/"
// after it; those whose names start with a dot only if that step does. In
// :bind and :unbind: the keymaps, and after "->" or ";" the commands. In
// :theme: the built-in themes and the theme files there are, each name
// once. In name order.
static Status find_completions(Editor *ed) {
    Str before = {ed->prompt.buf, ed->prompt.cursor}, word, typed;
    isize split = 0, i, command;
    ARRAY_OF(Str) found = {0};
    Arena *a = &ed->complete_arena;

    if (!a->base) TRY(arena_init(a, MB(64)));
    arena_reset(a);
    ed->complete_count = 0;
    ed->complete_at = -1;
    word = str_next_word(before, &split);
    command = typed_command_find(word);
    if (split == before.len) {
        typed = word;
        ed->complete_from = split - word.len;
        for (i = 0; i < typed_command_count(); i++) {
            const TypedCommand *c = typed_command_at(i);
            Str lists[2] = {str_from_cstr(c->name), str_from_cstr(c->aliases)}, name;
            isize k, at;
            for (k = 0; k < 2; k++) {
                at = 0;
                while ((name = str_next_word(lists[k], &at)).len > 0) {
                    if (str_starts_with(name, typed) && command_typed_lookup(ed, name) < 0) {
                        TRY(ARRAY_PUSH(a, &found, &name));
                    }
                }
            }
        }
        for (i = 0; i < command_id_count(ed); i++) {
            CommandInfo info = command_info(ed, i);
            Str name = str_from_cstr(info.name);
            if (info.registered && info.available && str_starts_with(name, typed)) {
                TRY(ARRAY_PUSH(a, &found, &name));
            }
        }
    } else if (command >= 0 && (command == typed_command_find(S("bind")) ||
                                command == typed_command_find(S("unbind")))) {
        // The first word after :bind or :unbind is a mode; in :bind, the
        // first after a "->" or ";" is a command.
        isize from = before.len, at = split, words = 0;
        Str previous = {0}, next = {0};
        while (from > split && before.ptr[from - 1] != ' ') from--;
        typed = (Str){before.ptr + from, before.len - from};
        ed->complete_from = from;
        while (at < from && (next = str_next_word((Str){before.ptr, from}, &at)).len > 0) {
            previous = next;
            words++;
        }
        for (i = 0; words == 0 && config_key_mode_name(i); i++) {
            Str name = str_from_cstr(config_key_mode_name(i));
            if (str_starts_with(name, typed)) TRY(ARRAY_PUSH(a, &found, &name));
        }
        if (words > 0 && command == typed_command_find(S("bind")) &&
            (str_eq(previous, S("->")) || str_eq(previous, S(";")))) {
            for (i = 0; i < command_id_count(ed); i++) {
                CommandInfo info = command_info(ed, i);
                Str name = str_from_cstr(info.name);
                if (info.available && str_starts_with(name, typed)) {
                    TRY(ARRAY_PUSH(a, &found, &name));
                }
            }
        }
    } else if (command >= 0 && command == typed_command_find(S("theme"))) {
        Str dirs[CONFIG_THEME_DIRS_MAX];
        isize dir_count = 0, d, k;
        while (split < before.len && before.ptr[split] == ' ') split++;
        typed = (Str){before.ptr + split, before.len - split};
        ed->complete_from = split;
        for (i = 0; i < THEME_BASE_COUNT; i++) {
            Str name = str_from_cstr(theme_base_name((ThemeBase)i));
            if (str_starts_with(name, typed)) TRY(ARRAY_PUSH(a, &found, &name));
        }
        TRY(config_theme_dirs(ed, a, dirs, &dir_count));
        for (d = 0; d < dir_count; d++) {
            DirList list;
            Status st = dir_read(a, dirs[d], &list, NULL);
            if (st == CX_ERR_OOM) return st;
            for (k = 0; st == CX_OK && k < list.len; k++) {
                Str name = list.items[k].name;
                isize seen;
                if (list.items[k].is_dir || !str_ends_with(name, S(".toml"))) continue;
                name.len -= 5;
                if (name.len == 0 || !str_starts_with(name, typed)) continue;
                seen = 0;
                while (seen < found.len && !str_eq(found.items[seen], name)) seen++;
                if (seen == found.len) TRY(ARRAY_PUSH(a, &found, &name));
            }
        }
    } else {
        Str dir, step, listed, home;
        DirList list;
        Status st;
        if (command < 0 || !typed_command_takes_path(command)) return CX_OK;
        while (split < before.len && before.ptr[split] == ' ') split++;
        typed = (Str){before.ptr + split, before.len - split};
        ed->complete_from = split;
        step = path_base(typed);
        dir = (Str){typed.ptr, typed.len - step.len};
        if (os_home_dir(a, &home) != CX_OK) home = (Str){0};
        TRY(path_expand_home(a, dir.len > 0 ? dir : S("."), home, &listed));
        st = dir_read(a, listed, &list, NULL);
        if (st == CX_ERR_OOM) return st;
        for (i = 0; st == CX_OK && i < list.len; i++) {
            const DirEntry *e = &list.items[i];
            Str full;
            bool is_dir = e->is_dir;
            StrBuf candidate;
            if (!str_starts_with(e->name, step)) continue;
            if (e->name.ptr[0] == '.' && (step.len == 0 || step.ptr[0] != '.')) continue;
            if (e->is_link) {
                TRY(path_join(a, listed, e->name, &full));
                is_dir = dir_exists(a, full);
            }
            strbuf_init(&candidate, a);
            TRY(strbuf_append(&candidate, dir));
            TRY(strbuf_append(&candidate, e->name));
            if (is_dir) TRY(strbuf_append_byte(&candidate, '/'));
            full = strbuf_str(&candidate);
            TRY(ARRAY_PUSH(a, &found, &full));
        }
    }
    sort_array(found.items, found.len, sizeof found.items[0], by_str, NULL);
    TRY(str_copy(a, typed, &ed->complete_typed));
    ed->complete_items = found.items;
    ed->complete_count = found.len;
    return CX_OK;
}

// Tab and shift-tab on the command line: put the next (or previous)
// candidate in place of the word being completed, round and back to the
// word as typed. A tab on a line other than the last tab left starts again
// from the line as it now is. Only the typed command line completes.
static Status prompt_complete(Editor *ed, bool forward) {
    Str old, text;
    isize at, n;
    Status st;
    if (ed->prompt_kind != PROMPT_COMMAND) return CX_OK;
    if (ed->complete_count == 0 || !str_eq(line_edit_text(&ed->prompt), ed->complete_line)) {
        TRY(find_completions(ed));
        if (ed->complete_count == 0) {
            editor_message(ed, false, "Nothing to complete");
            return CX_OK;
        }
    }
    n = ed->complete_count;
    at = ed->complete_at + (forward ? 1 : -1);
    if (at >= n) at = -1;
    if (at < -1) at = n - 1;
    if (n == 1) at = 0;
    old = ed->complete_at < 0 ? ed->complete_typed : ed->complete_items[ed->complete_at];
    text = at < 0 ? ed->complete_typed : ed->complete_items[at];
    st = line_edit_replace(&ed->prompt, ed->complete_from, ed->complete_from + old.len, text);
    if (st == CX_ERR_OVERFLOW) {
        editor_message(ed, true, "Line full: %d bytes", EDITOR_PROMPT_MAX);
        return CX_OK;
    }
    TRY(st);
    ed->complete_at = at;
    TRY(str_copy(&ed->complete_arena, line_edit_text(&ed->prompt), &ed->complete_line));
    if (at >= 0 && n > 1) editor_message(ed, false, "%d of %d", (int)at + 1, (int)n);
    return CX_OK;
}

static Status cmd_prompt_complete(const CommandContext *cc) {
    return prompt_complete(cc->ed, true);
}
static Status cmd_prompt_complete_previous(const CommandContext *cc) {
    return prompt_complete(cc->ed, false);
}

// --- Editing the line typed in: the command line, or a picker's query -----------

static Status input_move(const CommandContext *cc, LineEditTarget target) {
    line_edit_move(editor_input(cc->ed), target);
    return CX_OK;
}

static Status input_delete(const CommandContext *cc, LineEditTarget target) {
    line_edit_delete(editor_input(cc->ed), target);
    return CX_OK;
}

static Status cmd_input_cursor_left(const CommandContext *cc) {
    return input_move(cc, LINE_EDIT_CLUSTER_BACK);
}
static Status cmd_input_cursor_right(const CommandContext *cc) {
    return input_move(cc, LINE_EDIT_CLUSTER_FORWARD);
}
static Status cmd_input_cursor_start(const CommandContext *cc) {
    return input_move(cc, LINE_EDIT_START);
}
static Status cmd_input_cursor_end(const CommandContext *cc) { return input_move(cc, LINE_EDIT_END); }
static Status cmd_input_delete_char_forward(const CommandContext *cc) {
    return input_delete(cc, LINE_EDIT_CLUSTER_FORWARD);
}
static Status cmd_input_delete_word_backward(const CommandContext *cc) {
    return input_delete(cc, LINE_EDIT_WORD_BACK);
}
static Status cmd_input_delete_to_end(const CommandContext *cc) {
    return input_delete(cc, LINE_EDIT_END);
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
#define REGISTER_COMMAND ':'    // read-only: the last typed command line run

// The register the command being run is to use.
static u32 chosen_register(const CommandContext *cc) {
    return cc->register_name ? cc->register_name : REGISTER_DEFAULT;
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
// by the document's line break. They are also kept here as they were, and handed back in
// pieces if the clipboard still holds that same text when it is read.
// Where there is no clipboard to reach, "+" and "*" are plain registers.
static Status register_write(Editor *ed, u32 name, const Str *values, isize count) {
    char label[24];
    if (name == REGISTER_BLACK_HOLE) return CX_OK;
    if (name == REGISTER_PATH || name == REGISTER_INDICES || name == REGISTER_SELECTIONS ||
        name == REGISTER_COMMAND) {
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
    if (is_clipboard_register(name) && (ed->use_system_clipboard || ed->terminal_clipboard)) {
        Err err = {0};
        Str joined;
        Status st = CX_ERR_UNSUPPORTED;
        TRY(str_join(ed->scratch, values, count, text_line_ending_str(ed->doc->line_ending),
                     &joined));
        if (ed->use_system_clipboard) {
            st = clipboard_set(&ed->clipboard, ed->perm, ed->scratch, clipboard_kind(name), joined,
                               &err);
            if (st != CX_OK && st != CX_ERR_UNSUPPORTED) {
                editor_message(ed, true, "%s", err.msg);
                return st;
            }
        }
        if (st == CX_ERR_UNSUPPORTED && ed->terminal_clipboard) {
            if (joined.len > (isize)EDITOR_TERMINAL_CLIPBOARD_MAX) {
                editor_message(ed, true, "Too much text for the terminal's clipboard (%d KB at most)",
                               (int)(EDITOR_TERMINAL_CLIPBOARD_MAX / 1024));
                return CX_ERR_OVERFLOW;
            }
            if (!ed->terminal_arena.base) {
                st = arena_init(&ed->terminal_arena, MB(1));
                if (st != CX_OK) {
                    editor_message(ed, true, "Out of memory copying to the terminal's clipboard");
                    return st;
                }
                strbuf_init(&ed->terminal_out, &ed->terminal_arena);
            }
            isize queued = ed->terminal_out.len;
            st = term_encode_clipboard(name == REGISTER_PRIMARY, joined, &ed->terminal_out);
            if (st != CX_OK) {
                ed->terminal_out.len = queued;
                editor_message(ed, true, "Out of memory copying to the terminal's clipboard");
                return st;
            }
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
    if (name == REGISTER_PATH || name == REGISTER_COMMAND) {
        const LineHistory *commands = &ed->prompt_history[PROMPT_HISTORY_COMMANDS];
        if (name == REGISTER_COMMAND && commands->count == 0) return CX_OK;
        made = ARENA_ARRAY(ed->scratch, Str, 1);
        if (!made) return CX_ERR_OOM;
        made[0] = name == REGISTER_PATH ? editor_buffer_name(ed->buffer)
                                        : line_history_get(commands, commands->count - 1);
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
                TRY(rope_copy_str(ed->scratch, ed->doc->text, range_from(sel->items[i]),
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
        Status st = clipboard_get(&ed->clipboard, ed->perm, ed->scratch, clipboard_kind(name), &now,
                                  &err);
        if (st == CX_ERR_UNSUPPORTED) return CX_OK; // a plain register here
        if (st != CX_OK) {
            editor_message(ed, true, "%s", err.msg);
            *out_values = NULL;
            *out_count = 0;
            return st;
        }
        // Still what was put there from here? Then in the pieces it had.
        TRY(str_join(ed->scratch, *out_values, *out_count,
                     text_line_ending_str(ed->doc->line_ending), &joined));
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
// the primary one. Lines taken up to the end of a text that lacks a final line break are
// copied with one, as lines are everywhere else, so that pasting them makes lines.
// With `join`, the register gets one value, the pieces with `*join` between them.
static Status yank_selections(Editor *ed, u32 name, bool primary_only, const Str *join) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    isize count = primary_only ? 1 : sel->len, values_count = count, i;
    Str *values;
    if (name == REGISTER_BLACK_HOLE) return CX_OK; // nothing to copy for
    values = ARENA_ARRAY(ed->scratch, Str, count);
    if (!values) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        Range r = primary_only ? selection_primary(sel) : sel->items[i];
        isize from = range_from(r), to = range_to(r);
        TRY(rope_copy_str(ed->scratch, text, from, to, &values[i]));
        if (to > from && to == text.len && from == text_line_start(text, from) &&
            rope_byte_at(text, to - 1) != '\n') {
            TRY(str_concat(ed->scratch, values[i], text_line_ending_str(ed->doc->line_ending),
                           &values[i]));
        }
    }
    if (join) {
        Str joined;
        TRY(str_join(ed->scratch, values, count, *join, &joined));
        values[0] = joined;
        values_count = 1;
    }
    TRY(register_write(ed, name, values, values_count));
    if (registers_history_push(&ed->registers, values, values_count) != CX_OK) {
        editor_message(ed, true, "The yank history could not be added to");
    }
    return CX_OK;
}

static Status yank(Editor *ed, u32 name, bool primary_only, const Str *join) {
    isize count = primary_only ? 1 : ed->doc->selection.len;
    char label[24];
    TRY(yank_selections(ed, name, primary_only, join));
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

static Status cmd_yank(const CommandContext *cc) {
    return yank(cc->ed, chosen_register(cc), false, NULL);
}
static Status cmd_yank_to_clipboard(const CommandContext *cc) {
    return yank(cc->ed, REGISTER_CLIPBOARD, false, NULL);
}
static Status cmd_yank_main_selection_to_clipboard(const CommandContext *cc) {
    return yank(cc->ed, REGISTER_CLIPBOARD, true, NULL);
}

static bool ends_with_line_break(Str s) {
    return s.len > 0 && is_line_break(s.ptr[s.len - 1]);
}

typedef enum PutWhere { PUT_AFTER, PUT_BEFORE, PUT_REPLACE, PUT_AT_HEAD } PutWhere;

// Puts one of `values` at each selection, as one edit: after it, before it, in place of it, or
// at its head. Every line break in the values ("\r\n", "\n" or a lone "\r") goes in as the
// document's, `times` times over (1 at the head). When every value ends in a line break the
// paste is by lines: it goes on the line before or after instead of in the middle of one, and
// after a last line that has no line break it starts a new line. Except at the head, the put
// text ends up selected.
static Status put_values(Editor *ed, const Str *values, isize count, PutWhere where, isize times) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    Str eol = text_line_ending_str(ed->doc->line_ending);
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    bool linewise = where == PUT_AFTER || where == PUT_BEFORE;
    isize i;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; linewise && i < sel->len; i++) {
        linewise = ends_with_line_break(value_for(values, count, i));
    }
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        Str value;
        isize from = range_from(r), to = range_to(r);
        TRY(text_convert_line_breaks(ed->scratch, value_for(values, count, i), ed->doc->line_ending,
                                     &value));
        if (times > 1) TRY(str_repeat(ed->scratch, value, times, &value));
        if (where == PUT_AT_HEAD) {
            from = to = r.head;
        } else if (where != PUT_REPLACE) {
            bool after = where == PUT_AFTER;
            if (linewise) {
                from = after ? text_next_line_start(text, last_char(text, r))
                             : text_line_start(text, from);
                if (from == text.len && from > 0 && rope_byte_at(text, from - 1) != '\n') {
                    TRY(str_concat(ed->scratch, eol, (Str){value.ptr, value.len - eol.len},
                                   &value));
                }
            } else {
                from = after ? to : from;
            }
            to = from;
        }
        edits[i] = (TextEdit){from, to, value};
    }
    return where == PUT_AT_HEAD ? apply_edits(ed, edits, sel->len)
                                : apply_edits_reselect(ed, edits, sel->len, sel->primary);
}

// Puts what register `name` holds, as many times as the count asks for (once
// at the head), and remembers the paste for paste_cycle.
static Status put_register(const CommandContext *cc, u32 name, PutWhere where) {
    Editor *ed = cc->ed;
    const Str *values;
    isize count;
    bool some;
    TRY(register_read_some(ed, name, &values, &count, &some));
    if (!some) return CX_OK;
    TRY(put_values(ed, values, count, where, where == PUT_AT_HEAD ? 1 : count_or_one(cc)));
    if (where != PUT_AT_HEAD) {
        ed->put_cycle_buffer = cc->buffer->id;
        ed->put_cycle_changes = cc->doc->selection_changes;
        ed->put_cycle_index = name == REGISTER_DEFAULT ? 0 : -1;
    }
    return CX_OK;
}

// As many times as the count asks for: a picker's choice calls this, with no
// context of its own.
Status command_paste_history(Editor *ed, isize index) {
    CommandContext cc = command_context(ed);
    const Str *values;
    isize count;
    if (!registers_history_get(&ed->registers, index, &values, &count)) {
        editor_message(ed, true, "No such entry in the yank history");
        return CX_OK;
    }
    TRY(put_values(ed, values, count, PUT_AFTER, count_or_one(&cc)));
    ed->put_cycle_buffer = ed->buffer->id;
    ed->put_cycle_changes = ed->doc->selection_changes;
    ed->put_cycle_index = index;
    return CX_OK;
}

// Replaces what the latest paste put with the next older entry of the yank
// history, from the newest again after the oldest.
static Status cmd_paste_cycle(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Str *values;
    isize count, next;
    if (ed->put_cycle_buffer != cc->buffer->id ||
        ed->put_cycle_changes != cc->doc->selection_changes) {
        editor_message(ed, true, "Paste something first, then cycle through the yanks");
        return CX_OK;
    }
    next = ed->put_cycle_index + 1;
    if (!registers_history_get(&ed->registers, next, &values, &count)) {
        next = 0;
        if (!registers_history_get(&ed->registers, next, &values, &count)) {
            editor_message(ed, true, "Nothing has been yanked");
            return CX_OK;
        }
    }
    TRY(put_values(ed, values, count, PUT_REPLACE, count_or_one(cc)));
    ed->put_cycle_changes = cc->doc->selection_changes;
    ed->put_cycle_index = next;
    return CX_OK;
}

Status command_register_op(const CommandContext *cc, CommandRegister which, CommandRegisterOp op,
                           Str separator) {
    u32 name = which == COMMAND_REGISTER_CLIPBOARD ? REGISTER_CLIPBOARD
               : which == COMMAND_REGISTER_PRIMARY ? REGISTER_PRIMARY
                                                   : REGISTER_DEFAULT;
    if (op == COMMAND_OP_YANK_MAIN) return yank(cc->ed, name, true, NULL);
    if (op == COMMAND_OP_YANK_JOIN) {
        Str eol = text_line_ending_str(cc->doc->line_ending);
        return yank(cc->ed, name, false, separator.len > 0 ? &separator : &eol);
    }
    return put_register(cc, name,
                        op == COMMAND_OP_PASTE_AFTER    ? PUT_AFTER
                        : op == COMMAND_OP_PASTE_BEFORE ? PUT_BEFORE
                                                        : PUT_REPLACE);
}

static Status cmd_paste_after(const CommandContext *cc) {
    return put_register(cc, chosen_register(cc), PUT_AFTER);
}
static Status cmd_paste_before(const CommandContext *cc) {
    return put_register(cc, chosen_register(cc), PUT_BEFORE);
}
static Status cmd_paste_clipboard_after(const CommandContext *cc) {
    return put_register(cc, REGISTER_CLIPBOARD, PUT_AFTER);
}
static Status cmd_paste_clipboard_before(const CommandContext *cc) {
    return put_register(cc, REGISTER_CLIPBOARD, PUT_BEFORE);
}

static Status cmd_replace_with_yanked(const CommandContext *cc) {
    return put_register(cc, chosen_register(cc), PUT_REPLACE);
}
static Status cmd_replace_selections_with_clipboard(const CommandContext *cc) {
    return put_register(cc, REGISTER_CLIPBOARD, PUT_REPLACE);
}

// The key after `"` names the register for the command that follows.
static Status select_register_next_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    if (ch == 0) return CX_OK; // cancelled
    editor_choose_register(cc->ed, ch);
    return CX_OK;
}

static Status cmd_select_register(const CommandContext *cc) {
    cc->ed->next_key = select_register_next_key;
    return CX_OK;
}

// Inserts the register named by the next key at every cursor, a value for
// each.
static Status insert_register_next_key(const CommandContext *cc, Key key) {
    u32 name = command_key_char(key);
    if (name == 0) return CX_OK; // cancelled
    return put_register(cc, name, PUT_AT_HEAD);
}

static Status cmd_insert_register(const CommandContext *cc) {
    cc->ed->next_key = insert_register_next_key;
    return CX_OK;
}

// Inserts the first value of the register named by the next key into the
// line being typed in, as far as a paste there would go.
static Status input_insert_register_next_key(const CommandContext *cc, Key key) {
    u32 name = command_key_char(key);
    const Str *values;
    isize count;
    bool some;
    if (name == 0) return CX_OK; // cancelled
    TRY(register_read_some(cc->ed, name, &values, &count, &some));
    if (some) editor_input_insert(cc->ed, values[0]);
    return CX_OK;
}

static Status cmd_input_insert_register(const CommandContext *cc) {
    cc->ed->next_key = input_insert_register_next_key;
    return CX_OK;
}

bool command_awaits_register(const Editor *ed) {
    return ed->next_key == select_register_next_key || ed->next_key == insert_register_next_key ||
           ed->next_key == input_insert_register_next_key;
}

// ---------------------------------------------------------------------------
// Editing
// ---------------------------------------------------------------------------

Status command_insert_text(Editor *ed, Str text) {
    return put_values(ed, &text, 1, PUT_AT_HEAD, 1);
}

Status command_paste_text(Editor *ed, Str text) {
    return put_values(ed, &text, 1, ed->mode == MODE_INSERT ? PUT_AT_HEAD : PUT_BEFORE, 1);
}

// The pairs typed together in the document: those its language names, or
// the usual ones.
static Str auto_pairs_of(const Editor *ed) {
    const Language *language = ed->doc->syntax.language;
    if (language && language->auto_pairs_set) return language->auto_pairs;
    return S(AUTOPAIR_DEFAULT_PAIRS);
}

Status command_insert_char(Editor *ed, u32 codepoint) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    Str pairs = auto_pairs_of(ed);
    u32 closer = autopair_closer(pairs, codepoint);
    u8 bytes[2 * UTF8_MAX_BYTES];
    isize len, closer_len = 0, i, count = 0, shift = 0;
    TextEdit *edits;
    Range *ranges;
    TRY(utf8_encode(codepoint, bytes, &len));
    if (!ed->auto_pairs) return command_insert_text(ed, (Str){bytes, len});
    if (closer != 0) TRY(utf8_encode(closer, bytes + len, &closer_len));
    edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    if (!edits || !ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize at = sel->items[i].head;
        u32 before = at > 0 ? text_codepoint_at(text, text_prev_codepoint(text, at)).codepoint : 0;
        u32 after = at < text.len ? text_codepoint_at(text, at).codepoint : 0;
        AutoPairAction action = autopair_typed(pairs, before, codepoint, after);
        isize added = action == AUTOPAIR_OVER ? 0 : action == AUTOPAIR_PAIR ? len + closer_len : len;
        ranges[i] = range_point(at + shift + len);
        if (added > 0) edits[count++] = (TextEdit){at, at, {bytes, added}};
        shift += added;
    }
    return apply_edits_select(ed, edits, count, ranges, sel->len, sel->primary);
}

// One level of indentation: a tab, or that many spaces.
static Str indent_unit(const Editor *ed) {
    static const char SPACES[] = "                ";
    i32 indent = editor_indent(ed);
    _Static_assert(sizeof SPACES == EDITOR_INDENT_MAX + 1, "SPACES must hold the widest indent");
    _Static_assert(TEXT_INDENT_DETECT_MAX <= EDITOR_INDENT_MAX, "a detected indent must fit");
    return indent == 0 ? S("\t") : (Str){(const u8 *)SPACES, indent};
}

// Appends the indentation for a line opened from position `at`: that of the
// line holding `at`, as far as `at` reaches into it; and, if `deeper`, one
// level more when the last character before `at` on its line that is not
// blank opens a bracket.
static Status append_new_line_indent(const Editor *ed, Rope text, isize at, bool deeper,
                                     StrBuf *out) {
    isize start = text_line_start(text, at), end = text_indent_end(text, at), last = at, p;
    if (end > at) end = at;
    for (p = start; p < end; p++) TRY(strbuf_append_byte(out, rope_byte_at(text, p)));
    while (last > start && is_blank(rope_byte_at(text, last - 1))) last--;
    if (deeper && last > start) {
        u8 c = rope_byte_at(text, last - 1);
        if (c == '(' || c == '[' || c == '{') TRY(strbuf_append(out, indent_unit(ed)));
    }
    return CX_OK;
}

// Appends blanks that reach `column` in the document's indent style: where it
// indents with tabs, tabs as far as they go and then spaces; else spaces.
static Status append_indent_to(const Editor *ed, isize column, StrBuf *out) {
    isize tab = editor_tab_width(ed), done = 0;
    if (editor_indent(ed) == 0) {
        for (; done + tab <= column; done += tab) TRY(strbuf_append_byte(out, '\t'));
    }
    for (; done < column; done++) TRY(strbuf_append_byte(out, ' '));
    return CX_OK;
}

// Where the document's indent query puts a line (syntax_indent): `split` and
// `content` are as it has them. The tree is to be brought up to date first
// (editor_refresh_syntax).
static Status tree_indent(Editor *ed, isize split, isize content, SyntaxIndent *out) {
    return syntax_indent(&ed->doc->syntax, ed->scratch, ed->doc->text, split, content,
                         editor_indent_width(ed), editor_columns(ed), out);
}

// Opens new lines below or above the line of each cursor, as many as the
// count asks for, and enters insert mode with a cursor on each. A new line
// starts where the language's indent query puts it, if it has an opinion;
// else with the indentation of the line it was opened from and, below, one
// level more after an opening bracket. The primary becomes the cursor on the
// last line opened from the old primary.
static Status open_lines(const CommandContext *cc, bool below) {
    Editor *ed = cc->ed;
    const Selection *sel;
    TextEdit *edits;
    Range *ranges;
    Str eol = text_line_ending_str(cc->doc->line_ending);
    isize n = count_or_one(cc), i, k, shift = 0;
    TRY(enter_insert(cc, below ? INSERT_LINE_END : INSERT_LINE_START));
    editor_refresh_syntax(ed, cc->doc);
    sel = &cc->doc->selection;
    edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    ranges = ARENA_ARRAY(cc->scratch, Range, sel->len * n);
    if (!edits || !ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize at = sel->items[i].head;
        isize from = below ? at : text_indent_end(cc->doc->text, at);
        StrBuf indent, lines;
        SyntaxIndent tree;
        strbuf_init(&indent, cc->scratch);
        strbuf_init(&lines, cc->scratch);
        TRY(tree_indent(ed, at, -1, &tree));
        if (tree.column != SYNTAX_INDENT_NONE) {
            TRY(append_indent_to(ed, tree.column, &indent));
        } else {
            TRY(append_new_line_indent(ed, cc->doc->text, from, below, &indent));
        }
        for (k = 0; k < n; k++) {
            if (below) TRY(strbuf_append(&lines, eol));
            TRY(strbuf_append(&lines, strbuf_str(&indent)));
            ranges[i * n + k] = range_point(at + shift + lines.len);
            if (!below) TRY(strbuf_append(&lines, eol));
        }
        edits[i] = (TextEdit){at, at, strbuf_str(&lines)};
        shift += lines.len;
    }
    return apply_edits_select(ed, edits, sel->len, ranges, sel->len * n, sel->primary * n + n - 1);
}

static Status cmd_open_below(const CommandContext *cc) { return open_lines(cc, true); }
static Status cmd_open_above(const CommandContext *cc) { return open_lines(cc, false); }

// Puts as many empty lines as the count asks for below (or above) the
// lines of each selection, once per line however many selections it holds.
// The selections stay on the text they held.
static Status add_blank_lines(const CommandContext *cc, bool below) {
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    TextEdit *edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    Str lines;
    isize i, n = 0;
    if (!edits) return CX_ERR_OOM;
    TRY(str_repeat(cc->scratch, text_line_ending_str(cc->doc->line_ending), count_or_one(cc),
                   &lines));
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        isize at = below ? text_next_line_start(text, last_char(text, r))
                         : text_line_start(text, range_from(r));
        if (n > 0 && edits[n - 1].from >= at) continue;
        edits[n++] = (TextEdit){at, at, lines};
    }
    return apply_edits(cc->ed, edits, n);
}

static Status cmd_add_newline_below(const CommandContext *cc) { return add_blank_lines(cc, true); }
static Status cmd_add_newline_above(const CommandContext *cc) { return add_blank_lines(cc, false); }

static Status delete_selection(const CommandContext *cc, bool yank, bool then_insert) {
    Editor *ed = cc->ed;
    const Selection *sel = &cc->doc->selection;
    TextEdit *edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    isize i, count = 0;
    if (yank) TRY(yank_selections(ed, chosen_register(cc), false, NULL));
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

static Status cmd_delete_selection(const CommandContext *cc) {
    return delete_selection(cc, true, false);
}
static Status cmd_delete_selection_noyank(const CommandContext *cc) {
    return delete_selection(cc, false, false);
}
static Status cmd_change_selection(const CommandContext *cc) {
    return delete_selection(cc, true, true);
}
static Status cmd_change_selection_noyank(const CommandContext *cc) {
    return delete_selection(cc, false, true);
}

// --- Deleting beside the cursor, in insert mode ----------------------------------

// What to delete at bar cursor `p`: writes the span [*from, *to), which may
// be empty.
typedef void (*SpanFn)(const Editor *ed, Rope text, isize p, isize *from, isize *to);

static Status delete_spans(Editor *ed, SpanFn span) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i, count = 0, last_end = 0;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from, to;
        span(ed, text, sel->items[i].head, &from, &to);
        // Two cursors close together may reach for the same text.
        if (from < last_end) from = last_end;
        if (to <= from) continue;
        edits[count++] = (TextEdit){from, to, {0}};
        last_end = to;
    }
    return apply_edits(ed, edits, count);
}

// The character before the cursor; but where all that comes before it on
// its line is spaces, back to the indent stop before it; and with
// `auto-pairs`, between the two halves of an empty pair, both of them.
static void span_char_before(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    isize start = text_line_start(text, p), at = p;
    while (at > start && rope_byte_at(text, at - 1) == ' ') at--;
    *to = p;
    if (at == start && p > start) {
        isize width = editor_indent_width(ed);
        *from = start + (p - start - 1) / width * width;
        return;
    }
    *from = text_prev_grapheme(text, p);
    if (ed->auto_pairs && p > 0 && p < text.len) {
        Utf8Decoded before = text_codepoint_at(text, text_prev_codepoint(text, p));
        Utf8Decoded after = text_codepoint_at(text, p);
        u32 closer = autopair_closer(auto_pairs_of(ed), before.codepoint);
        if (closer != 0 && closer == after.codepoint) *to = p + after.len;
    }
}

static void span_char_after(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    (void)ed;
    *from = p;
    *to = text_next_grapheme(text, p);
}

// Back to the start of the word before the cursor; at the start of a line,
// just the line break before it.
static void span_word_before(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    (void)ed;
    *from = p > 0 && text_line_start(text, p) == p ? text_prev_grapheme(text, p)
                                                  : motion_prev_word_start(text, p, false);
    *to = p;
}

// On to the end of the word after the cursor; at the end of a line, just
// the line break after it.
static void span_word_after(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    (void)ed;
    *from = p;
    *to = p < text.len && text_line_end(text, p) == p ? text_next_grapheme(text, p)
                                                      : motion_next_word_end(text, p, false);
}

// Back to the start of the line; at the start already, the line break
// before it.
static void span_to_line_start(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    isize start = text_line_start(text, p);
    (void)ed;
    *from = start < p ? start : text_prev_grapheme(text, p);
    *to = p;
}

// On to the end of the line; at the end already, the line break after it.
static void span_to_line_end(const Editor *ed, Rope text, isize p, isize *from, isize *to) {
    isize end = text_line_end(text, p);
    (void)ed;
    *from = p;
    *to = end > p ? end : text_next_grapheme(text, p);
}

static Status cmd_delete_char_backward(const CommandContext *cc) {
    return delete_spans(cc->ed, span_char_before);
}
static Status cmd_delete_char_forward(const CommandContext *cc) {
    return delete_spans(cc->ed, span_char_after);
}
static Status cmd_delete_word_backward(const CommandContext *cc) {
    return delete_spans(cc->ed, span_word_before);
}
static Status cmd_delete_word_forward(const CommandContext *cc) {
    return delete_spans(cc->ed, span_word_after);
}
static Status cmd_kill_to_line_start(const CommandContext *cc) {
    return delete_spans(cc->ed, span_to_line_start);
}
static Status cmd_kill_to_line_end(const CommandContext *cc) {
    return delete_spans(cc->ed, span_to_line_end);
}
// A line break at each cursor. Where the language's indent query has an
// opinion (syntax_indent), the text after the cursor starts the new line
// where the query puts it, the blanks before it dropped; and where the query
// puts an empty line there deeper than that text (between a bracket and its
// partner), the text goes on a line of its own below, and the cursor on an
// empty line between. Elsewhere the new line is indented as
// append_new_line_indent says.
static Status cmd_insert_newline(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    Str eol = text_line_ending_str(cc->doc->line_ending);
    TextEdit *edits = ARENA_ARRAY(cc->scratch, TextEdit, sel->len);
    Range *ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
    isize i, shift = 0;
    if (!edits || !ranges) return CX_ERR_OOM;
    editor_refresh_syntax(ed, cc->doc);
    for (i = 0; i < sel->len; i++) {
        isize at = sel->items[i].head, end = text_line_end(text, at), content = at, to = at;
        isize cursor;
        SyntaxIndent empty, line = {SYNTAX_INDENT_NONE, -1};
        StrBuf value;
        strbuf_init(&value, cc->scratch);
        while (content < end && is_blank(rope_byte_at(text, content))) content++;
        if (content == end) content = -1;
        TRY(tree_indent(ed, at, -1, &empty));
        if (content >= 0 && empty.column != SYNTAX_INDENT_NONE) {
            TRY(tree_indent(ed, at, content, &line));
        }
        TRY(strbuf_append(&value, eol));
        if (empty.column == SYNTAX_INDENT_NONE ||
            (content >= 0 && line.column == SYNTAX_INDENT_NONE)) {
            TRY(append_new_line_indent(ed, text, at, true, &value));
            cursor = value.len;
        } else if (content < 0) {
            TRY(append_indent_to(ed, empty.column, &value));
            cursor = value.len;
        } else {
            bool between = line.column < empty.column;
            if (between) TRY(append_indent_to(ed, empty.column, &value));
            cursor = value.len;
            if (between) TRY(strbuf_append(&value, eol));
            TRY(append_indent_to(ed, line.column, &value));
            if (!between) cursor = value.len;
            to = i + 1 < sel->len ? num_min(content, sel->items[i + 1].head) : content;
        }
        edits[i] = (TextEdit){at, to, strbuf_str(&value)};
        ranges[i] = range_point(at + shift + cursor);
        shift += value.len - (to - at);
    }
    return apply_edits_select(ed, edits, sel->len, ranges, sel->len, sel->primary);
}

static Status cmd_insert_tab(const CommandContext *cc) {
    return command_insert_text(cc->ed, indent_unit(cc->ed));
}

// Ends the current undo step without leaving insert mode.
static Status cmd_commit_undo_checkpoint(const CommandContext *cc) {
    return document_commit(cc->doc, cc->ed->now_ms);
}

// --- Rewriting what is selected ----------------------------------------------------

// Replaces each selection with a rewritten copy of itself, keeping it
// selected. `rewrite` appends the new text for one code point, or, with `by_cluster`, for one
// grapheme cluster, which it is given by its first code point; line breaks are always
// handed over one code point at a time.
typedef Status (*RewriteFn)(StrBuf *out, u32 codepoint, const void *arg);

static Status rewrite_selections(Editor *ed, RewriteFn rewrite, const void *arg, bool by_cluster) {
    const Selection *sel = &ed->doc->selection;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize i;
    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]), at = 0;
        Str old;
        StrBuf out;
        TRY(rope_copy_str(ed->scratch, ed->doc->text, from, to, &old));
        strbuf_init(&out, ed->scratch);
        while (at < old.len) {
            Utf8Decoded d = utf8_decode(old, at);
            if (d.valid) {
                TRY(rewrite(&out, d.codepoint, arg));
            } else {
                TRY(strbuf_append(&out, (Str){old.ptr + at, d.len})); // leave bad bytes alone
            }
            at += by_cluster && d.valid && d.codepoint != '\n' && d.codepoint != '\r'
                      ? grapheme_next(old, at) - at
                      : d.len;
        }
        edits[i] = (TextEdit){from, to, strbuf_str(&out)};
    }
    return apply_edits_reselect(ed, edits, sel->len, sel->primary);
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

// Every character becomes the given text, except line breaks, which stay.
static Status rewrite_with_char(StrBuf *out, u32 cp, const void *arg) {
    const Str *replacement = arg;
    return cp == '\n' || cp == '\r' ? append_codepoint(out, cp) : strbuf_append(out, *replacement);
}

static Status cmd_to_uppercase(const CommandContext *cc) {
    return rewrite_selections(cc->ed, rewrite_upper, NULL, false);
}
static Status cmd_to_lowercase(const CommandContext *cc) {
    return rewrite_selections(cc->ed, rewrite_lower, NULL, false);
}
static Status cmd_switch_case(const CommandContext *cc) {
    return rewrite_selections(cc->ed, rewrite_switch_case, NULL, false);
}

static int compare_texts(const void *a, const void *b, void *ctx) {
    int order = str_compare(*(const Str *)a, *(const Str *)b);
    return *(const bool *)ctx ? -order : order;
}

Status command_sort_selections(Editor *ed, bool descending) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    isize count = sel->len, i;
    TextEdit *edits;
    Str *sorted;
    Str whole = {0};
    isize base = 0;

    if (sel->len == 1) {
        base = range_from(sel->items[0]);
        TRY(rope_copy_str(ed->scratch, text, base, range_to(sel->items[0]), &whole));
        count = 1;
        for (i = 0; i + 1 < whole.len; i++) {
            if (whole.ptr[i] == '\n') count++;
        }
    }
    if (count < 2) {
        editor_message(ed, false, "Nothing to sort: select several lines or use several selections");
        return CX_OK;
    }
    edits = ARENA_ARRAY(ed->scratch, TextEdit, count);
    sorted = ARENA_ARRAY(ed->scratch, Str, count);
    if (!edits || !sorted) return CX_ERR_OOM;
    if (sel->len == 1) {
        isize at = 0;
        for (i = 0; i < count; i++) {
            isize end = at;
            isize body;
            while (end < whole.len && whole.ptr[end] != '\n') end++;
            body = end > at && whole.ptr[end - 1] == '\r' ? end - 1 : end;
            edits[i] = (TextEdit){base + at, base + body, {whole.ptr + at, body - at}};
            at = end + 1;
        }
    } else {
        for (i = 0; i < count; i++) {
            Range r = sel->items[i];
            Str piece;
            TRY(rope_copy_str(ed->scratch, text, range_from(r), range_to(r), &piece));
            edits[i] = (TextEdit){range_from(r), range_to(r), piece};
        }
    }
    for (i = 0; i < count; i++) sorted[i] = edits[i].text;
    sort_array(sorted, count, sizeof *sorted, compare_texts, &descending);
    for (i = 0; i < count; i++) edits[i].text = sorted[i];
    if (sel->len == 1) return apply_edits_select(ed, edits, count, sel->items, 1, 0);
    return apply_edits_reselect(ed, edits, count, sel->primary);
}

Status command_reflow_selections(Editor *ed, isize width) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    isize count = 0, i;

    if (!edits) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from = text_line_start(text, range_from(sel->items[i]));
        isize to = text_line_end(text, last_char(text, sel->items[i]));
        if (count > 0 && from <= edits[count - 1].to) {
            edits[count - 1].to = num_max(edits[count - 1].to, to);
        } else {
            edits[count++] = (TextEdit){from, to, {0}};
        }
    }
    for (i = 0; i < count; i++) {
        Str old;
        TRY(rope_copy_str(ed->scratch, text, edits[i].from, edits[i].to, &old));
        TRY(reflow_text(ed->scratch, old, width, editor_columns(ed),
                        text_line_ending_str(ed->doc->line_ending), &edits[i].text));
    }
    return apply_edits_reselect(ed, edits, count, num_min(sel->primary, count - 1));
}

// The selection keeps to the same characters, a line break being one; an end
// of a range just before a line feed stays before the carriage return put in
// or taken out there.
Status command_set_line_ending(Editor *ed, TextLineEnding ending) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, text.newlines);
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    Transaction t = {0};
    isize line, count = 0, i;
    if ((!edits && text.newlines > 0) || !ranges) return CX_ERR_OOM;
    for (line = 0; line < text.newlines; line++) {
        isize line_feed = rope_line_to_byte(text, line + 1) - 1;
        bool crlf = line_feed > 0 && rope_byte_at(text, line_feed - 1) == '\r';
        if (ending == TEXT_LINE_ENDING_CRLF && !crlf) {
            edits[count++] = (TextEdit){line_feed, line_feed, S("\r")};
        } else if (ending == TEXT_LINE_ENDING_LF && crlf) {
            edits[count++] = (TextEdit){line_feed - 1, line_feed, {0}};
        }
    }
    if (count > 0) {
        TRY(changeset_from_edits(ed->scratch, text.len, edits, count, &t.changes));
        for (i = 0; i < sel->len; i++) {
            ranges[i] = range_new(changeset_map_pos(&t.changes, sel->items[i].anchor, ASSOC_BEFORE),
                                  changeset_map_pos(&t.changes, sel->items[i].head, ASSOC_BEFORE));
        }
        TRY(selection_from_ranges(ed->scratch, ranges, sel->len, sel->primary, &t.selection));
        TRY(document_apply(ed->doc, &t));
    }
    ed->doc->line_ending = ending;
    return CX_OK;
}

// Replaces every character selected with the one the key stands for; `enter`
// gives the document's line break.
static Status replace_next_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    u8 bytes[UTF8_MAX_BYTES];
    Str with = {bytes, 0};
    if (ch == 0) return CX_OK; // cancelled
    if (ch == '\n') {
        with = text_line_ending_str(cc->doc->line_ending);
    } else {
        TRY(utf8_encode(ch, bytes, &with.len));
    }
    return rewrite_selections(cc->ed, rewrite_with_char, &with, true);
}

static Status cmd_replace(const CommandContext *cc) {
    cc->ed->next_key = replace_next_key;
    return CX_OK;
}

// Adds `amount` to the date, time or number under each cursor (date_find,
// then number_find, so that 2026-12-11 is a date and not three numbers),
// which is then selected. A selection with none there, or whose result would
// overflow, stays as it was; so does one on the same one as the one before
// it, which is changed once.
static Status add_to_numbers(Editor *ed, i64 amount) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdit *edits = ARENA_ARRAY(ed->scratch, TextEdit, sel->len);
    Range *ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
    bool *changed = ARENA_ARRAY(ed->scratch, bool, sel->len);
    Transaction t = {0};
    isize i, n = 0, shift = 0;
    if (!edits || !ranges || !changed) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize c = cursor_pos(text, sel->items[i]), start = text_line_start(text, c), from, to;
        Str line, sum;
        Status st;
        bool is_date;
        changed[i] = false;
        TRY(rope_copy_str(ed->scratch, text, start, text_line_end(text, c), &line));
        is_date = date_find(line, c - start, &from, &to);
        if (!is_date && !number_find(line, c - start, &from, &to)) continue;
        if (n > 0 && start + from < edits[n - 1].to) {
            ranges[i] = ranges[i - 1];
            changed[i] = changed[i - 1];
            continue;
        }
        if (is_date) {
            st = date_add(ed->scratch, (Str){line.ptr + from, to - from}, c - start - from, amount,
                          &sum);
        } else {
            st = number_add(ed->scratch, (Str){line.ptr + from, to - from}, amount, &sum);
        }
        if (st == CX_ERR_OVERFLOW) continue;
        TRY(st);
        edits[n++] = (TextEdit){start + from, start + to, sum};
        ranges[i] = range_new(start + from + shift, start + from + shift + sum.len);
        changed[i] = true;
        shift += sum.len - (to - from);
    }
    if (n == 0) return CX_OK;
    TRY(changeset_from_edits(ed->scratch, text.len, edits, n, &t.changes));
    for (i = 0; i < sel->len; i++) {
        Range r = sel->items[i];
        if (changed[i]) continue;
        ranges[i] = range_new(changeset_map_pos(&t.changes, r.anchor, ASSOC_BEFORE),
                              changeset_map_pos(&t.changes, r.head, ASSOC_BEFORE));
    }
    TRY(selection_from_ranges(ed->scratch, ranges, sel->len, sel->primary, &t.selection));
    return document_apply(ed->doc, &t);
}

static Status cmd_increment(const CommandContext *cc) {
    return add_to_numbers(cc->ed, count_or_one(cc));
}
static Status cmd_decrement(const CommandContext *cc) {
    return add_to_numbers(cc->ed, -count_or_one(cc));
}

// --- Whole lines ----------------------------------------------------------------------

// Calls `edit` once for each selection with the lines it touches, `first`
// to `last`, leaving out those an earlier selection took, and applies the
// replacements it appends to `out`, which must be in ascending order. A
// selection whose lines were all taken is passed over. `arg` is passed
// through to `edit` untouched.
typedef Status (*LineEditFn)(Editor *ed, Rope text, isize first, isize last, const void *arg,
                             TextEdits *out);

static Status edit_lines(Editor *ed, LineEditFn edit, const void *arg) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    TextEdits edits = {0};
    isize i, done_through = -1;
    for (i = 0; i < sel->len; i++) {
        isize line = rope_byte_to_line(text, range_from(sel->items[i]));
        isize last = rope_byte_to_line(text, last_char(text, sel->items[i]));
        if (line <= done_through) line = done_through + 1;
        if (line <= last) TRY(edit(ed, text, line, last, arg, &edits));
        if (last > done_through) done_through = last;
    }
    return apply_edits(ed, edits.items, edits.len);
}

// Adds one level of indentation to each line that is not empty.
static Status line_indent(Editor *ed, Rope text, isize first, isize last, const void *arg,
                          TextEdits *out) {
    isize line;
    (void)arg;
    for (line = first; line <= last; line++) {
        isize start = rope_line_to_byte(text, line);
        TextEdit e = {start, start, indent_unit(ed)};
        if (text_line_end(text, start) > start) TRY(ARRAY_PUSH(ed->scratch, out, &e));
    }
    return CX_OK;
}

// Removes one level of indentation from each line: a tab, or up to an
// indent stop's width of spaces.
static Status line_unindent(Editor *ed, Rope text, isize first, isize last, const void *arg,
                            TextEdits *out) {
    isize line, width = editor_indent_width(ed);
    (void)arg;
    for (line = first; line <= last; line++) {
        isize start = rope_line_to_byte(text, line), end = text_line_end(text, start), n = 0;
        TextEdit e;
        if (start < end && rope_byte_at(text, start) == '\t') {
            n = 1;
        } else {
            while (n < width && start + n < end && rope_byte_at(text, start + n) == ' ') n++;
        }
        e = (TextEdit){start, start + n, {0}};
        if (n > 0) TRY(ARRAY_PUSH(ed->scratch, out, &e));
    }
    return CX_OK;
}

static Status repeat_line_edit(const CommandContext *cc, LineEditFn edit) {
    isize i, n = count_or_one(cc);
    for (i = 0; i < n; i++) TRY(edit_lines(cc->ed, edit, NULL));
    return CX_OK;
}

static Status cmd_indent(const CommandContext *cc) { return repeat_line_edit(cc, line_indent); }
static Status cmd_unindent(const CommandContext *cc) { return repeat_line_edit(cc, line_unindent); }

// Starts the text of each line of the selections where the language's indent
// query puts it (syntax_indent), as one edit that changes only the blanks a
// line starts with, in the document's indent style. Empty lines, and lines
// the query has no opinion of, are left as they are. A line aligned after a
// bracket on a line that moves moves with it.
static Status cmd_reindent(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const Selection *sel = &cc->doc->selection;
    Rope text = cc->doc->text;
    TextEdits edits = {0};
    ARRAY_OF(isize) moved = {0}; // for each edit, how many columns its line moved right
    isize i, k, line, done_through = -1;
    if (!editor_syntax_ready(ed)) return CX_OK;
    if (!cc->doc->syntax.language->indents) {
        editor_message(ed, true, "%s has no indent query", cc->doc->syntax.language->name);
        return CX_OK;
    }
    for (i = 0; i < sel->len; i++) {
        isize first = rope_byte_to_line(text, range_from(sel->items[i]));
        isize last = rope_byte_to_line(text, last_char(text, sel->items[i]));
        for (line = num_max(first, done_through + 1); line <= last; line++) {
            isize start = rope_line_to_byte(text, line), lead = text_indent_end(text, start);
            isize column, shift = 0;
            SyntaxIndent want;
            StrBuf indent;
            Str old;
            TextEdit e;
            if (lead == text_line_end(text, start)) continue;
            TRY(tree_indent(ed, start, lead, &want));
            if (want.column == SYNTAX_INDENT_NONE) continue;
            if (want.anchor >= 0) {
                isize anchor_line = text_line_start(text, want.anchor);
                k = edits.len - 1;
                while (k >= 0 && edits.items[k].from > anchor_line) k--;
                if (k >= 0 && edits.items[k].from == anchor_line) shift = moved.items[k];
            }
            column = num_max(want.column + shift, 0);
            strbuf_init(&indent, cc->scratch);
            TRY(append_indent_to(ed, column, &indent));
            TRY(rope_copy_str(cc->scratch, text, start, lead, &old));
            if (str_eq(old, strbuf_str(&indent))) continue;
            e = (TextEdit){start, lead, strbuf_str(&indent)};
            shift = column - text_column_at(text, lead, editor_columns(ed));
            TRY(ARRAY_PUSH(cc->scratch, &edits, &e));
            TRY(ARRAY_PUSH(cc->scratch, &moved, &shift));
        }
        done_through = num_max(done_through, last);
    }
    return apply_edits(ed, edits.items, edits.len);
}

// --- Comments ---------------------------------------------------------------------------

typedef enum CommentKind {
    COMMENT_LINE,
    COMMENT_BLOCK,
    COMMENT_EITHER // line comments if the language has a token for them, else block
} CommentKind;

// The lines of one selection as a block for comment_toggle_lines; `arg` is
// the token.
static Status lines_toggle_comment(Editor *ed, Rope text, isize first, isize last,
                                   const void *arg, TextEdits *out) {
    const Str *token = arg;
    return comment_toggle_lines(ed->scratch, text, first, last, *token, out);
}

// Toggles comments of the kind asked for with the tokens of the buffer's
// language: line comments on the lines of each selection, each selection
// deciding for itself, or a block comment in each selection, which then
// selects what it became, tokens included. Without a token for it, the
// message line says so and nothing changes.
static Status toggle_comments(Editor *ed, CommentKind kind) {
    const Language *language = ed->doc->syntax.language;
    const Selection *sel = &ed->doc->selection;
    TextEdits edits = {0};
    bool has_line = language && language->comment_token.len > 0;
    bool has_block = language && language->block_comment_start.len > 0;
    isize i, k, shift = 0;
    if (kind == COMMENT_EITHER) kind = has_line ? COMMENT_LINE : COMMENT_BLOCK;
    if (kind == COMMENT_LINE && has_line) {
        return edit_lines(ed, lines_toggle_comment, &language->comment_token);
    }
    if (kind == COMMENT_BLOCK && has_block) {
        Range *ranges = ARENA_ARRAY(ed->scratch, Range, sel->len);
        if (!ranges) return CX_ERR_OOM;
        for (i = 0; i < sel->len; i++) {
            Range r = sel->items[i];
            isize from = range_from(r) + shift, to, before = edits.len;
            TRY(comment_toggle_block(ed->scratch, ed->doc->text, range_from(r), range_to(r),
                                     language->block_comment_start,
                                     language->block_comment_end, &edits));
            for (k = before; k < edits.len; k++) {
                shift += edits.items[k].text.len - (edits.items[k].to - edits.items[k].from);
            }
            to = range_to(r) + shift;
            ranges[i] = r.anchor <= r.head ? range_new(from, to) : range_new(to, from);
        }
        return apply_edits_select(ed, edits.items, edits.len, ranges, sel->len, sel->primary);
    }
    if (!language) {
        editor_message(ed, true, "The buffer is in no language, so it has no comment tokens");
    } else {
        editor_message(ed, true, "%s has no %s comment token", language->name,
                       kind == COMMENT_LINE ? "line" : "block");
    }
    return CX_OK;
}

static Status cmd_toggle_comments(const CommandContext *cc) {
    return toggle_comments(cc->ed, COMMENT_EITHER);
}
static Status cmd_toggle_line_comments(const CommandContext *cc) {
    return toggle_comments(cc->ed, COMMENT_LINE);
}
static Status cmd_toggle_block_comments(const CommandContext *cc) {
    return toggle_comments(cc->ed, COMMENT_BLOCK);
}

// Joins each line the selections touch to the one after it: the line break
// and the indentation that follows become a single space. A selection
// within one line joins that line to the next. With `select_spaces`, the
// spaces put in become the selection (a cursor where a join put none),
// the first of the primary's being the primary.
static Status join_lines(Editor *ed, bool select_spaces) {
    const Selection *sel = &ed->doc->selection;
    Rope text = ed->doc->text;
    ARRAY_OF(TextEdit) edits = {0};
    isize i, done_through = -1, primary = 0;
    for (i = 0; i < sel->len; i++) {
        isize line = rope_byte_to_line(text, range_from(sel->items[i]));
        isize last = rope_byte_to_line(text, last_char(text, sel->items[i]));
        if (last == line) last = line + 1;
        if (last > text.newlines) last = text.newlines;
        if (line <= done_through) line = done_through + 1;
        if (i == sel->primary) primary = edits.len;
        for (; line < last; line++) {
            isize end = text_line_end(text, rope_line_to_byte(text, line));
            isize next = rope_line_to_byte(text, line + 1);
            isize resume = text_indent_end(text, next);
            // Nothing follows on the next line: no space is wanted either.
            bool blank_next = resume == text_line_end(text, next);
            TextEdit e = {end, resume, blank_next ? (Str){0} : S(" ")};
            TRY(ARRAY_PUSH(ed->scratch, &edits, &e));
        }
        if (last - 1 > done_through) done_through = last - 1;
    }
    if (!select_spaces) return apply_edits(ed, edits.items, edits.len);
    return apply_edits_reselect(ed, edits.items, edits.len, num_min(primary, edits.len - 1));
}

static Status cmd_join_selections(const CommandContext *cc) { return join_lines(cc->ed, false); }
static Status cmd_join_selections_space(const CommandContext *cc) {
    return join_lines(cc->ed, true);
}

// --- History ------------------------------------------------------------------------

Status command_history_move(Editor *ed, HistoryMove move, isize n) {
    bool stepwise = move == HISTORY_UNDO || move == HISTORY_REDO;
    bool back = move == HISTORY_UNDO || move == HISTORY_EARLIER;
    isize i;
    bool moved = false;
    for (i = 0; i < (stepwise ? n : 1); i++) {
        TRY(document_history_move(ed->doc, ed->scratch, ed->now_ms, move, stepwise ? 1 : n,
                                  &moved));
        if (!moved) break;
    }
    if (!moved) {
        editor_message(ed, false,
                       move == HISTORY_REVISION ? "Already there, or no such revision"
                       : back                   ? "Already at the oldest change"
                                                : "Already at the newest change");
    }
    return CX_OK;
}

static Status cmd_undo(const CommandContext *cc) {
    return command_history_move(cc->ed, HISTORY_UNDO, count_or_one(cc));
}
static Status cmd_redo(const CommandContext *cc) {
    return command_history_move(cc->ed, HISTORY_REDO, count_or_one(cc));
}
static Status cmd_earlier(const CommandContext *cc) {
    return command_history_move(cc->ed, HISTORY_EARLIER, count_or_one(cc));
}
static Status cmd_later(const CommandContext *cc) {
    return command_history_move(cc->ed, HISTORY_LATER, count_or_one(cc));
}

// ---------------------------------------------------------------------------
// The syntax tree
// ---------------------------------------------------------------------------

// The range a step through the tree leads to, facing the way `r` faces.
// Where the step leads nowhere, `r`.
static Range range_tree_step(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const SyntaxStep *step = arg;
    isize from, to;
    if (!syntax_step(&cc->doc->syntax, *step, range_from(r), range_to(r), &from, &to)) return r;
    return cursor_widen(text, r.head < r.anchor ? range_new(to, from) : range_new(from, to));
}

// Takes every range a step through the tree, `count` times. Out to the
// parent, the selection it grew from is kept; in to a child, a selection kept
// so is gone back to first (document_grow_selection).
static Status tree_step(const CommandContext *cc, SyntaxStep step) {
    isize i, k, n = count_or_one(cc);
    if (!editor_syntax_ready(cc->ed)) return CX_OK;
    for (i = 0; i < n; i++) {
        const Selection *sel = &cc->doc->selection;
        Range *ranges;
        Selection grown;
        bool retraced = false;
        if (step == SYNTAX_FIRST_CHILD) TRY(document_retrace_selection(cc->doc, &retraced));
        if (retraced) continue;
        if (step != SYNTAX_PARENT) {
            TRY(map_ranges(cc, range_tree_step, &step));
            continue;
        }
        ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
        if (!ranges) return CX_ERR_OOM;
        for (k = 0; k < sel->len; k++) {
            ranges[k] = range_tree_step(cc, cc->doc->text, sel->items[k], &step);
        }
        TRY(selection_from_ranges(cc->scratch, ranges, sel->len, sel->primary, &grown));
        TRY(document_grow_selection(cc->doc, &grown));
    }
    return CX_OK;
}

static Status cmd_expand_selection(const CommandContext *cc) { return tree_step(cc, SYNTAX_PARENT); }
static Status cmd_shrink_selection(const CommandContext *cc) {
    return tree_step(cc, SYNTAX_FIRST_CHILD);
}
static Status cmd_select_next_sibling(const CommandContext *cc) {
    return tree_step(cc, SYNTAX_NEXT_SIBLING);
}
static Status cmd_select_prev_sibling(const CommandContext *cc) {
    return tree_step(cc, SYNTAX_PREV_SIBLING);
}

// The cursor to one end of the node around it.
static Range range_parent_end(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const bool *to_end = arg;
    isize from, to, pos;
    if (!syntax_step(&cc->doc->syntax, SYNTAX_PARENT, range_from(r), range_to(r), &from, &to)) {
        return r;
    }
    pos = *to_end && to > from ? text_prev_grapheme(text, to) : from;
    return cursor_move(text, r, pos, extending(cc->ed));
}

static Status move_parent_end(const CommandContext *cc, bool to_end) {
    if (!editor_syntax_ready(cc->ed)) return CX_OK;
    return map_ranges(cc, range_parent_end, &to_end);
}

static Status cmd_move_parent_node_end(const CommandContext *cc) { return move_parent_end(cc, true); }
static Status cmd_move_parent_node_start(const CommandContext *cc) {
    return move_parent_end(cc, false);
}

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

static Status cmd_select_all_children(const CommandContext *cc) {
    return select_nodes(cc->ed, SYNTAX_CHILDREN);
}
static Status cmd_select_all_siblings(const CommandContext *cc) {
    return select_nodes(cc->ed, SYNTAX_SIBLINGS);
}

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

static Status surround_add_next_key(const CommandContext *cc, Key key) {
    const Selection *sel = &cc->doc->selection;
    u32 ch = command_key_char(key);
    Surround with;
    TextEdit *edits;
    Range *ranges;
    isize i, n = 0, shift = 0;

    if (ch == 0 || ch == '\n' || ch == '\t') return CX_OK; // Escape and the like: cancel
    if (!surround_for(ch, &with)) return CX_OK;
    edits = ARENA_ARRAY(cc->scratch, TextEdit, 2 * sel->len);
    ranges = ARENA_ARRAY(cc->scratch, Range, sel->len);
    if (!edits || !ranges) return CX_ERR_OOM;
    for (i = 0; i < sel->len; i++) {
        isize from = range_from(sel->items[i]), to = range_to(sel->items[i]);
        Str open = {with.open, with.open_len}, close = {with.close, with.close_len};
        // Where one range ends and the next begins at the same place, the
        // closing of the one and the opening of the other go in together.
        if (n > 0 && edits[n - 1].from == from) {
            TRY(str_concat(cc->scratch, edits[n - 1].text, open, &edits[n - 1].text));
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
    return apply_edits_select(cc->ed, edits, n, ranges, sel->len, sel->primary);
}

static Status cmd_surround_add(const CommandContext *cc) {
    cc->ed->next_key = surround_add_next_key;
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
        isize opened, closed;
        if (!syntax_pair(&ed->doc->syntax, text, range_from(sel->items[i]),
                         range_to(sel->items[i]), open, close, &opened, &closed)) {
            continue;
        }
        marks[count++] = (SurroundMark){opened, false};
        marks[count++] = (SurroundMark){closed, true};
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

static Status surround_delete_next_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    if (ch == 0) return CX_OK; // Escape and the like: cancel
    return surround_change(cc->ed, ch, NULL);
}

static Status cmd_surround_delete(const CommandContext *cc) {
    cc->ed->next_key = surround_delete_next_key;
    return CX_OK;
}

// The second key of a replacement: what to put in place of the pair the
// first key named; `enter` puts the document's line break.
static Status surround_replace_with_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    Surround with;
    if (ch == 0 || !surround_for(ch, &with)) return CX_OK;
    if (ch == '\n') {
        Str eol = text_line_ending_str(cc->doc->line_ending);
        memcpy(with.open, eol.ptr, (usize)eol.len);
        memcpy(with.close, eol.ptr, (usize)eol.len);
        with.open_len = with.close_len = eol.len;
    }
    return surround_change(cc->ed, cc->ed->surround_from, &with);
}

static Status surround_replace_next_key(const CommandContext *cc, Key key) {
    u32 ch = command_key_char(key);
    if (ch == 0) return CX_OK;
    cc->ed->surround_from = ch;
    cc->ed->next_key = surround_replace_with_key;
    return CX_OK;
}

static Status cmd_surround_replace(const CommandContext *cc) {
    cc->ed->next_key = surround_replace_next_key;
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
    switch (command_key_char(key)) {
    case 'f': *out = LANGUAGE_OBJECT_FUNCTION; return true;
    case 't': *out = LANGUAGE_OBJECT_CLASS; return true;
    case 'a': *out = LANGUAGE_OBJECT_PARAMETER; return true;
    case 'c': *out = LANGUAGE_OBJECT_COMMENT; return true;
    case 'T': *out = LANGUAGE_OBJECT_TEST; return true;
    case 'e': *out = LANGUAGE_OBJECT_ENTRY; return true;
    case 'x': *out = LANGUAGE_OBJECT_MARKUP; return true;
    default: return false;
    }
}

typedef struct ObjectAsk {
    LanguageObject object;
    bool inside;
} ObjectAsk;

// The object the range lies in, facing the way the range faces. Where it
// lies in none, the range.
static Range range_object(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const ObjectAsk *ask = arg;
    isize from, to;
    if (!syntax_object_around(&cc->doc->syntax, ask->object, ask->inside, range_from(r),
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

// Brackets and quotes are found as syntax_pair finds them.
static Range range_plain_object(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const PlainAsk *ask = arg;
    const Syntax *syntax = &cc->doc->syntax;
    isize from = range_from(r), to = range_to(r), pos = cursor_pos(text, r);
    u32 open = 0, close = 0;
    bool found;
    switch (ask->key) {
    case 'w': found = textobject_word(text, pos, false, !ask->inside, &from, &to); break;
    case 'W': found = textobject_word(text, pos, true, !ask->inside, &from, &to); break;
    case 'p': found = textobject_paragraph(text, pos, !ask->inside, &from, &to); break;
    default:
        // From here `from` and `to` are where the two delimiters are.
        found = (ask->key == 'm' || textobject_delimiters(ask->key, &open, &close)) &&
                syntax_pair(syntax, text, from, to, open, close, &from, &to);
        // A selection that is already the whole pair is asking for the next
        // one out: look again from one character wider on each side.
        if (found && !ask->inside && from == range_from(r) && to + 1 == range_to(r) && from > 0 &&
            to + 1 < text.len) {
            found = syntax_pair(syntax, text, from - 1, to + 2, open, close, &from, &to);
        }
        if (ask->inside) {
            from++;
        } else {
            to++;
        }
        break;
    }
    // Nothing between a pair with nothing in it: the range stays.
    if (!found || to <= from) return r;
    return r.head < r.anchor ? range_new(to, from) : range_new(from, to);
}

static Status select_object(const CommandContext *cc, Key key, bool inside) {
    ObjectAsk ask = {LANGUAGE_OBJECT_FUNCTION, inside};
    PlainAsk plain = {command_key_char(key), inside};
    u32 open, close;
    if (plain.key == 0) return CX_OK; // Escape, or any other non-character: cancel
    if (plain.key == 'w' || plain.key == 'W' || plain.key == 'p' || plain.key == 'm' ||
        textobject_delimiters(plain.key, &open, &close)) {
        return map_ranges(cc, range_plain_object, &plain);
    }
    if (!object_for_key(key, &ask.object)) {
        editor_message(cc->ed, true, "No text object goes by that key (w W p m ( [ { < \" ' ` f t a c T e x)");
        return CX_OK;
    }
    if (!objects_ready(cc->ed)) return CX_OK;
    return map_ranges(cc, range_object, &ask);
}

static Status object_around_next_key(const CommandContext *cc, Key key) {
    return select_object(cc, key, false);
}
static Status object_inside_next_key(const CommandContext *cc, Key key) {
    return select_object(cc, key, true);
}

static Status cmd_select_textobject_around(const CommandContext *cc) {
    cc->ed->next_key = object_around_next_key;
    return CX_OK;
}

static Status cmd_select_textobject_inside(const CommandContext *cc) {
    cc->ed->next_key = object_inside_next_key;
    return CX_OK;
}

typedef struct ObjectGo {
    LanguageObject object;
    bool forward;
} ObjectGo;

// The next object after the cursor (or the one before), selected: facing
// forward when gone to forward, backward when backward, so that the cursor
// is at the end reached first. Extending keeps the anchor where it was.
static Range range_object_next(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const ObjectGo *go = arg;
    isize from, to;
    // From where the range starts, not from the cursor: with an object
    // selected, "the one before" is then before it, not itself again.
    if (!syntax_object_next(&cc->doc->syntax, go->object, go->forward, range_from(r), text.len,
                            &from, &to)) {
        return r;
    }
    if (extending(cc->ed)) return cursor_move(text, r, from, true);
    return cursor_widen(text, go->forward ? range_new(from, to) : range_new(to, from));
}

static Status goto_object(const CommandContext *cc, LanguageObject object, bool forward) {
    ObjectGo go = {object, forward};
    isize i, n = count_or_one(cc);
    if (!objects_ready(cc->ed)) return CX_OK;
    TRY(editor_record_jump(cc->ed));
    for (i = 0; i < n; i++) TRY(map_ranges(cc, range_object_next, &go));
    return CX_OK;
}

static Status cmd_goto_next_function(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_FUNCTION, true);
}
static Status cmd_goto_prev_function(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_FUNCTION, false);
}
static Status cmd_goto_next_class(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_CLASS, true);
}
static Status cmd_goto_prev_class(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_CLASS, false);
}
static Status cmd_goto_next_parameter(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_PARAMETER, true);
}
static Status cmd_goto_prev_parameter(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_PARAMETER, false);
}
static Status cmd_goto_next_comment(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_COMMENT, true);
}
static Status cmd_goto_prev_comment(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_COMMENT, false);
}
static Status cmd_goto_next_test(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_TEST, true);
}
static Status cmd_goto_prev_test(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_TEST, false);
}
static Status cmd_goto_next_entry(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_ENTRY, true);
}
static Status cmd_goto_prev_entry(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_ENTRY, false);
}
static Status cmd_goto_next_markup(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_MARKUP, true);
}
static Status cmd_goto_prev_markup(const CommandContext *cc) {
    return goto_object(cc, LANGUAGE_OBJECT_MARKUP, false);
}

// ---------------------------------------------------------------------------
// Diagnostics and language servers
// ---------------------------------------------------------------------------

// Selects what a diagnostic of the document of `b` is about (its first
// character, if it is about none) as the only selection, having recorded
// where the cursor was and shown `b` if it was not.
static Status select_diagnostic(Editor *ed, Buffer *b, const Diagnostic *said) {
    Range where = said->to > said->from ? range_new(said->from, said->to) : range_point(said->from);
    TRY(editor_record_jump(ed));
    TRY(editor_show_buffer(ed, b));
    where = cursor_widen(ed->doc->text, where);
    return editor_select(ed, &where, 1, 0);
}

static Status goto_diagnostic(const CommandContext *cc, bool backward) {
    const Diagnostics *list = &cc->doc->diagnostics;
    isize at = range_from(selection_primary(&cc->doc->selection));
    const Diagnostic *said;
    isize n = count_or_one(cc);
    if (list->count == 0) {
        editor_message(cc->ed, false, "Nothing is said to be wrong with this file");
        return CX_OK;
    }
    do {
        said = diagnostics_next(list, at, backward);
        at = said->from;
    } while (--n > 0);
    return select_diagnostic(cc->ed, cc->buffer, said);
}

static Status cmd_goto_next_diagnostic(const CommandContext *cc) {
    return goto_diagnostic(cc, false);
}
static Status cmd_goto_prev_diagnostic(const CommandContext *cc) {
    return goto_diagnostic(cc, true);
}

static Status goto_diagnostic_end(const CommandContext *cc, bool last) {
    const Diagnostics *list = &cc->doc->diagnostics;
    if (list->count == 0) {
        editor_message(cc->ed, false, "Nothing is said to be wrong with this file");
        return CX_OK;
    }
    return select_diagnostic(cc->ed, cc->buffer, &list->items[last ? list->count - 1 : 0]);
}

Status command_yank_diagnostics(Editor *ed, Str register_name) {
    const Diagnostics *list = &ed->doc->diagnostics;
    isize at = range_from(selection_primary(&ed->doc->selection)), i, count = 0;
    u32 name = REGISTER_CLIPBOARD;
    Str *values;
    if (register_name.len > 0) {
        Utf8Decoded decoded = utf8_decode(register_name, 0);
        if (decoded.len != register_name.len) {
            editor_message(ed, true, "yank-diagnostic needs one register name");
            return CX_ERR_INVALID_ARG;
        }
        name = decoded.codepoint;
    }
    values = ARENA_ARRAY(ed->scratch, Str, list->count > 0 ? list->count : 1);
    if (!values) return CX_ERR_OOM;
    for (i = diagnostics_first_reaching(list, at); i < list->count && list->items[i].from <= at;
         i++) {
        const Diagnostic *said = &list->items[i];
        if (said->to > at || said->from == at) values[count++] = said->message;
    }
    if (count == 0) {
        editor_message(ed, true, "No diagnostic under the cursor");
        return CX_ERR_NOT_FOUND;
    }
    TRY(register_write(ed, name, values, count));
    editor_message(ed, false, "Yanked %d diagnostic%s", (int)count, count == 1 ? "" : "s");
    return CX_OK;
}

static Status cmd_goto_first_diagnostic(const CommandContext *cc) {
    return goto_diagnostic_end(cc, false);
}
static Status cmd_goto_last_diagnostic(const CommandContext *cc) {
    return goto_diagnostic_end(cc, true);
}

// ---------------------------------------------------------------------------
// Changes from the file at git's HEAD
// ---------------------------------------------------------------------------

typedef enum ChangeGo { CHANGE_NEXT, CHANGE_PREV, CHANGE_FIRST, CHANGE_LAST } ChangeGo;

// The lines of a hunk of the document's diff (editor/vcs_diff.h) selected,
// facing the way gone; extending, the cursor goes to the hunk's far end. A
// hunk of lines removed is the first character of the line after them. The
// next starts after the cursor's line, the previous before the range's first
// line; with none that way the range stays.
static Range range_change(const CommandContext *cc, Rope text, Range r, const void *arg) {
    const ChangeGo *go = arg;
    const VcsDiff *diff = &cc->doc->diff;
    bool forward = *go == CHANGE_NEXT || *go == CHANGE_LAST;
    isize at = *go == CHANGE_FIRST ? 0 : diff->hunk_count - 1, from, to;
    if (*go == CHANGE_NEXT) {
        at = diff_hunk_near(diff->hunks, diff->hunk_count,
                            rope_byte_to_line(text, cursor_pos(text, r)), true);
    } else if (*go == CHANGE_PREV) {
        at = diff_hunk_near(diff->hunks, diff->hunk_count, rope_byte_to_line(text, range_from(r)),
                            false);
    }
    if (at < 0) return r;
    from = rope_line_to_byte(text, diff->hunks[at].new_from);
    to = rope_line_to_byte(text, diff->hunks[at].new_to);
    if (extending(cc->ed)) {
        return cursor_move(text, r, forward && to > from ? text_prev_grapheme(text, to) : from, true);
    }
    return cursor_widen(text, forward ? range_new(from, to) : range_new(to, from));
}

static Status goto_change(const CommandContext *cc, ChangeGo go) {
    isize i, n = go == CHANGE_NEXT || go == CHANGE_PREV ? count_or_one(cc) : 1;
    if (cc->doc->diff.hunk_count == 0) {
        editor_message(cc->ed, false, "No changes");
        return CX_OK;
    }
    TRY(editor_record_jump(cc->ed));
    for (i = 0; i < n; i++) TRY(map_ranges(cc, range_change, &go));
    return CX_OK;
}

static Status cmd_goto_next_change(const CommandContext *cc) { return goto_change(cc, CHANGE_NEXT); }
static Status cmd_goto_prev_change(const CommandContext *cc) { return goto_change(cc, CHANGE_PREV); }
static Status cmd_goto_first_change(const CommandContext *cc) { return goto_change(cc, CHANGE_FIRST); }
static Status cmd_goto_last_change(const CommandContext *cc) { return goto_change(cc, CHANGE_LAST); }

// Puts each hunk that a range touches back to the base's lines, as one edit.
// A range touches the hunks of the lines it covers, and a hunk of lines
// removed just before one of them, or (at the end of the text) just after
// its last. The base's lines are written with the document's line ending
// when the base uses the other.
static Status cmd_reset_diff_change(const CommandContext *cc) {
    Document *d = cc->doc;
    const Selection *sel = &d->selection;
    const DiffHunk *hunks;
    TextEdit *edits;
    TextLineEnding base_ending;
    isize count, n = 0, h, i = 0;

    if (!d->diff.has_base) {
        editor_message(cc->ed, false, "No version at HEAD to go back to");
        return CX_OK;
    }
    TRY(vcs_diff_hunks_now(d, cc->scratch, &hunks, &count));
    edits = ARENA_ARRAY(cc->scratch, TextEdit, count > 0 ? count : 1);
    if (!edits) return CX_ERR_OOM;
    base_ending = text_detect_line_ending(d->diff.base, d->line_ending);
    for (h = 0; h < count; h++) {
        const DiffHunk *k = &hunks[h];
        isize lo = k->new_from, hi = k->new_to > k->new_from ? k->new_to - 1 : k->new_from;
        isize from = rope_line_to_byte(d->text, k->new_from);
        Str old;
        if (lo > 0 && k->new_from == k->new_to && from == d->text.len) lo--;
        while (i < sel->len && rope_byte_to_line(d->text, last_char(d->text, sel->items[i])) < lo) {
            i++;
        }
        if (i == sel->len) break;
        if (rope_byte_to_line(d->text, range_from(sel->items[i])) > hi) continue;
        TRY(rope_copy_str(cc->scratch, d->diff.base, rope_line_to_byte(d->diff.base, k->old_from),
                          rope_line_to_byte(d->diff.base, k->old_to), &old));
        if (base_ending != d->line_ending) {
            TRY(text_convert_line_breaks(cc->scratch, old, d->line_ending, &old));
        }
        edits[n++] = (TextEdit){from, rope_line_to_byte(d->text, k->new_to), old};
    }
    if (n == 0) {
        editor_message(cc->ed, false, "No change under the cursor");
        return CX_OK;
    }
    return apply_edits(cc->ed, edits, n);
}

// Where the name under the cursor is defined, asked of a language server; or
// where none can answer, from the syntax tree (syntax/locals.h), the cursor
// going to the start of the definition. If the tree does not know either,
// the server is asked all the same, to say why it cannot answer.
static Status cmd_goto_definition(const CommandContext *cc) {
    Document *d = cc->doc;
    SyntaxSpan def = {0};
    Range where;
    bool found = false;
    if (!language_servers_can_locate(cc->ed, LSP_LOCATION_DEFINITION)) {
        editor_refresh_syntax(cc->ed, d);
        TRY(locals_definition(&d->syntax, cc->scratch, d->text,
                              cursor_pos(d->text, selection_primary(&d->selection)), &found,
                              &def));
    }
    if (!found) return language_servers_goto(cc->ed, LSP_LOCATION_DEFINITION);
    TRY(editor_record_jump(cc->ed));
    where = cursor_widen(d->text, range_point(def.from));
    TRY(editor_select(cc->ed, &where, 1, 0));
    editor_center_view(cc->ed);
    return CX_OK;
}

// Selects each place in the document that names the thing under the primary
// cursor, the one the cursor is in primary: as a language server says, or
// where none can answer, as the syntax tree knows (syntax/locals.h). If the
// tree does not know either, the server is asked all the same, to say why
// it cannot answer.
static Status cmd_select_references(const CommandContext *cc) {
    Document *d = cc->doc;
    isize at = cursor_pos(d->text, selection_primary(&d->selection)), count = 0, i, primary = 0;
    SyntaxSpan *spans = NULL;
    Range *ranges;
    if (!language_servers_can_highlight(cc->ed)) {
        editor_refresh_syntax(cc->ed, d);
        TRY(locals_references(&d->syntax, cc->scratch, d->text, at, &spans, &count));
    }
    if (count == 0) return language_servers_highlight(cc->ed);
    ranges = ARENA_ARRAY(cc->scratch, Range, count);
    if (!ranges) return CX_ERR_OOM;
    for (i = 0; i < count; i++) {
        if (spans[i].from <= at && at < spans[i].to) primary = i;
        ranges[i] = cursor_widen(d->text, range_new(spans[i].from, spans[i].to));
    }
    return editor_select(cc->ed, ranges, count, primary);
}
static Status cmd_goto_declaration(const CommandContext *cc) {
    return language_servers_goto(cc->ed, LSP_LOCATION_DECLARATION);
}
static Status cmd_goto_type_definition(const CommandContext *cc) {
    return language_servers_goto(cc->ed, LSP_LOCATION_TYPE_DEFINITION);
}
static Status cmd_goto_implementation(const CommandContext *cc) {
    return language_servers_goto(cc->ed, LSP_LOCATION_IMPLEMENTATION);
}
static Status cmd_goto_reference(const CommandContext *cc) {
    return language_servers_goto(cc->ed, LSP_LOCATION_REFERENCES);
}
static Status cmd_incoming_calls(const CommandContext *cc) {
    return language_servers_calls(cc->ed, true);
}
static Status cmd_outgoing_calls(const CommandContext *cc) {
    return language_servers_calls(cc->ed, false);
}

// An item of a picker of diagnostics holds the id of its buffer above, and
// below the byte offset its diagnostic starts at, clamped to what 32 bits
// hold; not its place in the list, which a new list from the server may have
// replaced while the picker was open. The first diagnostic starting there is
// chosen, or, if there is none now, the place itself.
static Status accept_diagnostic(Editor *ed, const PickerItem *item) {
    Buffer *b = editor_buffer_by_id(ed, (i32)((u64)item->data >> 32));
    const Diagnostics *list;
    Diagnostic place = {.severity = DIAGNOSTIC_ERROR};
    isize at, i;
    if (!b) {
        editor_message(ed, true, "That buffer has been closed");
        return CX_OK;
    }
    list = &b->doc.diagnostics;
    at = num_min((isize)((u64)item->data & UINT32_MAX), b->doc.text.len);
    for (i = 0; i < list->count; i++) {
        if (list->items[i].from == at) return select_diagnostic(ed, b, &list->items[i]);
    }
    place.from = place.to = at;
    return select_diagnostic(ed, b, &place);
}

static Status place_of_diagnostic(Editor *ed, const PickerItem *item, PickerPlace *out) {
    const Buffer *b = editor_buffer_by_id(ed, (i32)((u64)item->data >> 32));
    isize at = (isize)((u64)item->data & UINT32_MAX);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (!b) return CX_OK;
    out->buffer_id = b->id;
    out->line = rope_byte_to_line(b->doc.text, num_min(at, b->doc.text.len));
    return CX_OK;
}

// The picker of every diagnostic has, beside those of open documents, those
// of files that are not open, whose data is below 0 (language_servers_list_closed).
static Status accept_any_diagnostic(Editor *ed, const PickerItem *item) {
    return item->data < 0 ? language_servers_go_to_closed(ed, item) : accept_diagnostic(ed, item);
}

static Status place_of_any_diagnostic(Editor *ed, const PickerItem *item, PickerPlace *out) {
    return item->data < 0 ? language_servers_closed_place(ed, item, out)
                          : place_of_diagnostic(ed, item, out);
}

// The diagnostics of the document being edited in a picker, in columns:
// "line:column", severity, message; or with `every`, those of every open
// document, the first column "path:line:column", and then those the
// language servers have of files that are not open (language_servers.c adds
// those in the same columns).
static Status open_diagnostics_picker(Editor *ed, bool every) {
    static const PickerColumn COLUMNS[] = {
        {"line", false, false}, {"severity", true, false}, {"message", true, false}};
    static const PickerColumn EVERY_COLUMNS[] = {
        {"path", true, true}, {"severity", true, false}, {"message", true, false}};
    StrBuf line;
    bool asked = false;
    isize n, i;
    TRY(picker_begin(&ed->picker, every ? "Workspace diagnostics" : "Diagnostics",
                     every ? accept_any_diagnostic : accept_diagnostic));
    picker_set_columns(&ed->picker, every ? EVERY_COLUMNS : COLUMNS, (isize)ARRAY_COUNT(COLUMNS));
    ed->picker.place = every ? place_of_any_diagnostic : place_of_diagnostic;
    strbuf_init(&line, ed->scratch);
    for (n = 0; n < ed->buffer_count; n++) {
        const Buffer *b = ed->buffers[n];
        const Diagnostics *list = &b->doc.diagnostics;
        Rope text = b->doc.text;
        Str name = editor_display_path(ed, editor_buffer_name(b));
        if (!every && b != ed->buffer) continue;
        for (i = 0; i < list->count; i++) {
            const Diagnostic *said = &list->items[i];
            isize row = rope_byte_to_line(text, said->from);
            isize at = num_min(said->from, (isize)UINT32_MAX);
            Str fields[3];
            strbuf_clear(&line);
            if (every) {
                TRY(strbuf_appendf(&line, "%.*s:", (int)name.len, (const char *)name.ptr));
            }
            TRY(strbuf_appendf(&line, "%d:%d", (int)row + 1,
                               (int)(said->from - rope_line_to_byte(text, row)) + 1));
            fields[0] = strbuf_str(&line);
            fields[1] = str_from_cstr(diagnostics_severity_name(said->severity));
            fields[2] = said->message;
            TRY(picker_add_fields(&ed->picker, fields, (i64)(((u64)b->id << 32) | (u64)at)));
        }
    }
    if (every) TRY(language_servers_list_closed(ed, accept_any_diagnostic, &asked));
    // A server asked may yet have something to say: the picker waits for it.
    return editor_open_picker(ed, asked   ? NULL
                                  : every ? "Nothing is said to be wrong with any file"
                                          : "Nothing is said to be wrong with this file");
}

static Status cmd_diagnostics_picker(const CommandContext *cc) {
    return open_diagnostics_picker(cc->ed, false);
}
static Status cmd_workspace_diagnostics_picker(const CommandContext *cc) {
    return open_diagnostics_picker(cc->ed, true);
}

// ---------------------------------------------------------------------------
// Pickers
// ---------------------------------------------------------------------------

// --- The keys of an open picker ----------------------------------------------------

// A page is the list as drawn; the same sum as in editor.c's render_picker.
static isize picker_page(const Editor *ed) {
    i32 view_height = editor_view_height(ed);
    isize rows = picker_list_rows(&ed->picker, view_height - (view_height >= 12 ? 2 : 0));
    return rows > 1 ? rows - 1 : 1;
}

// Moves the selection, in the list as it is for what has been typed so far
// (typing alone does not bring it up to date: see picker_filter).
static Status picker_step(Editor *ed, isize by) {
    TRY(picker_filter(&ed->picker));
    picker_move(&ed->picker, by);
    return CX_OK;
}

static Status cmd_picker_next(const CommandContext *cc) {
    return picker_step(cc->ed, 1);
}

static Status cmd_picker_previous(const CommandContext *cc) {
    return picker_step(cc->ed, -1);
}

static Status cmd_picker_page_down(const CommandContext *cc) {
    return picker_step(cc->ed, picker_page(cc->ed));
}

static Status cmd_picker_page_up(const CommandContext *cc) {
    return picker_step(cc->ed, -picker_page(cc->ed));
}

// Further than any list is long: a picker holds fewer items than an i32.
static Status cmd_picker_first(const CommandContext *cc) {
    return picker_step(cc->ed, -(isize)INT32_MAX);
}

static Status cmd_picker_last(const CommandContext *cc) {
    return picker_step(cc->ed, (isize)INT32_MAX);
}

static Status cmd_picker_cancel(const CommandContext *cc) {
    editor_close_picker(cc->ed);
    return CX_OK;
}

// Closes the picker and hands the chosen item to whoever opened it; with
// items marked, each of them in turn, in the order of the list, the first
// failure stopping the rest. With nothing matching and nothing marked there
// is nothing to choose, and the picker stays.
static Status accept_picked(Editor *ed) {
    Picker *p = &ed->picker;
    const PickerItem *chosen;
    PickerAcceptFn accept = p->accept;
    PickerItem *items;
    isize count = 0, i;
    // What was typed just before counts: "abc" and enter in one burst picks
    // the best match for "abc", not what was on screen.
    TRY(picker_filter(p));
    chosen = picker_selected(p);
    if ((!chosen && p->marked_count == 0) || ed->mode != MODE_PICKER) return CX_OK;
    // Copies: what a choice leads to may open another picker over this one.
    items = ARENA_ARRAY(ed->scratch, PickerItem, p->marked_count > 0 ? p->marked_count : 1);
    if (!items) return CX_ERR_OOM;
    if (p->marked_count == 0) {
        items[count++] = *chosen;
    } else {
        for (i = 0; i < p->count; i++) {
            if (p->items[i].marked) items[count++] = p->items[i];
        }
    }
    for (i = 0; i < count; i++) TRY(str_copy(ed->scratch, items[i].text, &items[i].text));
    editor_close_picker(ed);
    for (i = 0; i < count && accept; i++) TRY(accept(ed, &items[i]));
    return CX_OK;
}

static Status picker_use_last_pattern(Editor *ed, bool *out_used) {
    Picker *p = &ed->picker;
    ArenaMark mark;
    Str plain;

    *out_used = false;
    if (global_search_use_last_pattern(ed)) {
        *out_used = true;
        return CX_OK;
    }
    if (p->navigated || p->used_default_query || p->marked_count > 0) return CX_OK;
    if (str_trim(line_edit_text(&p->query)).len > 0) return CX_OK;

    mark = arena_mark(ed->scratch);
    if (search_plain_pattern(ed->scratch, search_last_pattern(ed), ' ', &plain) != CX_OK) {
        arena_rewind(mark);
        return CX_ERR_OOM;
    }
    plain = str_trim(plain);
    if (plain.len == 0) {
        arena_rewind(mark);
        return CX_OK;
    }
    line_edit_clear(&p->query);
    editor_input_insert(ed, plain);
    arena_rewind(mark);
    if (p->query.len == 0) return CX_OK;
    p->used_default_query = true;
    *out_used = true;
    return picker_filter(p);
}

static Status cmd_picker_accept(const CommandContext *cc) {
    bool used = false;
    TRY(picker_use_last_pattern(cc->ed, &used));
    return used ? CX_OK : accept_picked(cc->ed);
}

// Marks the item selected, or unmarks it, and moves to the next. Only the
// items of a picker of places (Picker.place) can be marked.
static Status cmd_picker_toggle_mark(const CommandContext *cc) {
    Picker *p = &cc->ed->picker;
    if (!p->place) {
        editor_message(cc->ed, true, "Nothing here can be marked");
        return CX_OK;
    }
    TRY(picker_filter(p));
    picker_toggle_mark(p);
    picker_move(p, 1);
    return CX_OK;
}

static Status cmd_picker_mark_all(const CommandContext *cc) {
    Picker *p = &cc->ed->picker;
    if (!p->place) {
        editor_message(cc->ed, true, "Nothing here can be marked");
        return CX_OK;
    }
    TRY(picker_filter(p));
    picker_mark_all(p);
    return CX_OK;
}

// accept_picked in a new window split off the one being edited: every
// picker's choice goes to a place in the window being edited, which is then
// the new one. If the choice fails, or leaves the new window showing what
// the old one does (the place has gone, or the file would not open), the new
// window closes again. A picker whose choice goes nowhere (Picker.no_place)
// says so and stays open, as it does when there is no room for another
// window.
// The window being edited after the split is read from the editor: it is no
// longer the context's.
static Status picker_accept_in_split(const CommandContext *cc, bool side_by_side) {
    Editor *ed = cc->ed;
    Window *old = cc->window, *w;
    Status st;
    if (ed->picker.no_place) {
        editor_message(ed, true, "What is chosen here does not open in a window");
        return CX_OK;
    }
    TRY(picker_filter(&ed->picker));
    if (!picker_selected(&ed->picker)) return CX_OK;
    TRY(editor_split(ed, side_by_side));
    w = ed->window;
    if (w == old) return CX_OK;
    st = accept_picked(ed);
    if (ed->window == w &&
        (st != CX_OK || (w->buffer == old->buffer && old->parked &&
                         selection_eq(&old->selection.selection, &ed->doc->selection)))) {
        TRY(editor_close_window(ed, w));
    }
    return st;
}

static Status cmd_picker_accept_vsplit(const CommandContext *cc) {
    return picker_accept_in_split(cc, true);
}

static Status cmd_picker_accept_hsplit(const CommandContext *cc) {
    return picker_accept_in_split(cc, false);
}

// Removes the character before the cursor; backing out of an empty query
// leaves.
static Status cmd_picker_delete_char(const CommandContext *cc) {
    if (cc->ed->picker.query.len == 0) return cmd_picker_cancel(cc);
    line_edit_delete(&cc->ed->picker.query, LINE_EDIT_CLUSTER_BACK);
    return CX_OK;
}

static Status cmd_picker_clear(const CommandContext *cc) {
    line_edit_clear(&cc->ed->picker.query);
    return CX_OK;
}

// Flips the "picker-preview" setting.
static Status cmd_picker_toggle_preview(const CommandContext *cc) {
    cc->ed->preview.enabled = !cc->ed->preview.enabled;
    return CX_OK;
}

// --- Things to pick ------------------------------------------------------------------

// The files of the project, and the files below the current directory.
static Status cmd_file_picker(const CommandContext *cc) {
    return file_picker_open(cc->ed, (Str){0}, true);
}

static Status cmd_file_picker_in_current_directory(const CommandContext *cc) {
    return file_picker_open(cc->ed, (Str){0}, false);
}

static Status show_picked_buffer(Editor *ed, const PickerItem *item) {
    Buffer *b = editor_buffer_by_id(ed, (i32)item->data);
    if (!b) return CX_OK; // closed in the meantime
    TRY(editor_record_jump(ed));
    return editor_show_buffer(ed, b);
}

// A buffer, at the line of its cursor.
static Status place_of_buffer(Editor *ed, const PickerItem *item, PickerPlace *out) {
    const Buffer *b = editor_buffer_by_id(ed, (i32)item->data);
    *out = (PickerPlace){0, {0}, -1, 0};
    if (!b) return CX_OK;
    out->buffer_id = b->id;
    out->line =
        rope_byte_to_line(b->doc.text, cursor_pos(b->doc.text, selection_primary(&b->doc.selection)));
    return CX_OK;
}

// The open buffers: the one last shown first, since that is the one most
// often wanted, then the rest in order, and the current one last. Each has
// its flags ("*" the buffer being edited, "+" unsaved changes) and its path.
static Status cmd_buffer_picker(const CommandContext *cc) {
    static const PickerColumn COLUMNS[] = {{"flags", false, false}, {"path", true, true}};
    Editor *ed = cc->ed;
    isize pass, i;
    TRY(picker_begin(&ed->picker, "Buffers", show_picked_buffer));
    picker_set_columns(&ed->picker, COLUMNS, (isize)ARRAY_COUNT(COLUMNS));
    ed->picker.place = place_of_buffer;
    for (pass = 0; pass < 3; pass++) {
        for (i = 0; i < ed->buffer_count; i++) {
            const Buffer *b = ed->buffers[i];
            isize rank = 1, flag_count = 0;
            u8 flags[2];
            Str fields[2];
            if (b == cc->window->last_buffer) {
                rank = 0;
            } else if (b == cc->buffer) {
                rank = 2;
            }
            if (rank != pass) continue;
            if (b == cc->buffer) flags[flag_count++] = '*';
            if (document_is_modified(&b->doc)) flags[flag_count++] = '+';
            fields[0] = (Str){flags, flag_count};
            fields[1] = editor_display_path(ed, editor_buffer_name(b));
            TRY(picker_add_fields(&ed->picker, fields, b->id));
        }
    }
    return editor_open_picker(ed, "No buffers");
}

// Lists the buffers again in the buffer picker, if that is the picker open,
// keeping what was typed and, as far as it goes, the place in the list. In a
// context made now: a buffer has just been closed, and the focus may have
// moved with it.
Status command_relist_buffer_picker(Editor *ed) {
    CommandContext cc = command_context(ed);
    Str query;
    isize place;
    if (ed->mode != MODE_PICKER || ed->picker.accept != show_picked_buffer) return CX_OK;
    TRY(str_copy(ed->scratch, line_edit_text(&ed->picker.query), &query));
    place = ed->picker.selected;
    TRY(cmd_buffer_picker(&cc));
    TRY(line_edit_insert(&ed->picker.query, query));
    TRY(picker_filter(&ed->picker));
    if (ed->picker.match_count > 0) {
        ed->picker.selected = place < ed->picker.match_count ? place : ed->picker.match_count - 1;
    }
    return CX_OK;
}

// Closes the buffer selected in the buffer picker and lists the buffers
// again. A buffer with unsaved changes is kept, as `:bc` keeps it, until the
// dialog's answer closes it (CX_ERR_BUSY).
static Status cmd_picker_close_buffer(const CommandContext *cc) {
    Editor *ed = cc->ed;
    const PickerItem *chosen;
    Buffer *b;

    if (ed->picker.accept != show_picked_buffer) {
        editor_message(ed, true, "Only the buffer list closes buffers");
        return CX_OK;
    }
    TRY(picker_filter(&ed->picker));
    chosen = picker_selected(&ed->picker);
    b = chosen ? editor_buffer_by_id(ed, (i32)chosen->data) : NULL;
    if (!b) return CX_OK;
    if (document_is_modified(&b->doc)) return command_ask_close_buffer(ed, b);
    TRY(editor_close_buffer(ed, b));
    return command_relist_buffer_picker(ed);
}

// The picker is not discarded when it closes: it stays as it was left, its
// items in its own arenas, until the next picker is begun. So reopening is
// only showing it again.
static Status cmd_last_picker(const CommandContext *cc) {
    if (!cc->ed->picker.accept || cc->ed->picker.count == 0) {
        editor_message(cc->ed, true, "No picker to reopen");
        return CX_OK;
    }
    return editor_open_picker(cc->ed, NULL);
}

// ---------------------------------------------------------------------------
// Macros and repeat
// ---------------------------------------------------------------------------

// Where a macro goes when no register is chosen for it.
#define REGISTER_MACRO '@'

// Starts recording keys, or stops and puts what was recorded in a register
// as text: the keys in key notation, separated by spaces. A macro can then
// be pasted, edited and yanked back like any other text.
static Status cmd_record_macro(const CommandContext *cc) {
    Editor *ed = cc->ed;
    char label[24];
    StrBuf text;
    Str value;
    isize len;

    if (!ed->macro_recording) {
        ed->macro_register = cc->register_name ? cc->register_name : REGISTER_MACRO;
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
    strbuf_init(&text, cc->scratch);
    TRY(key_format_sequence(ed->macro.items, len, &text));
    value = strbuf_str(&text);
    TRY(register_write(ed, ed->macro_register, &value, 1));
    editor_message(ed, false, "Recorded %d key%s to %s", (int)len, len == 1 ? "" : "s",
                   register_label(ed->macro_register, label));
    return CX_OK;
}

// Presses the keys held, as text, in a register. A macro may replay another,
// up to EDITOR_REPLAY_DEPTH_MAX deep; past that, the whole replay stops with
// a message, which is how a macro that replays itself ends. The register
// being recorded into is not replayed, and the keys that asked for it are
// not recorded.
static Status cmd_replay_macro(const CommandContext *cc) {
    Editor *ed = cc->ed;
    u32 name = cc->register_name ? cc->register_name : REGISTER_MACRO;
    char label[24];
    const Str *values;
    isize count, key_count;
    Key *keys;
    Str text, bad;
    bool some;

    if (ed->macro_recording && name == ed->macro_register) {
        // The keys that asked (with the two that named the register, if any
        // did) leave the recording: a macro holding them would replay itself.
        isize asked = ed->pending_count + (cc->register_name ? 2 : 0);
        ed->macro.len -= asked < ed->macro.len ? asked : ed->macro.len;
        editor_message(ed, true, "Still recording to %s", register_label(name, label));
        return CX_OK;
    }
    TRY(register_read_some(ed, name, &values, &count, &some));
    if (!some) return CX_OK;
    text = values[0];
    keys = ARENA_ARRAY(cc->scratch, Key, text.len + 1);
    if (!keys) return CX_ERR_OOM;
    if (key_parse_sequence(text, 0, keys, text.len + 1, &key_count, &bad) != CX_OK) {
        editor_message(ed, true, "%s does not hold keys: '%.*s' is not one",
                       register_label(name, label), (int)bad.len, (const char *)bad.ptr);
        return CX_OK;
    }
    return editor_replay_keys(ed, keys, key_count, count_or_one(cc));
}

// Does again what the last stay in insert mode did: the command that began
// it and everything typed until it ended.
static Status cmd_repeat_last_insert(const CommandContext *cc) {
    Editor *ed = cc->ed;
    if (ed->insert.len == 0 || ed->insert_open) return CX_OK;
    return editor_replay_keys(ed, ed->insert.items, ed->insert.len, count_or_one(cc));
}

// ---------------------------------------------------------------------------
// Windows
// ---------------------------------------------------------------------------

static Status cmd_vsplit(const CommandContext *cc) {
    return editor_split(cc->ed, true);
}

static Status cmd_hsplit(const CommandContext *cc) {
    return editor_split(cc->ed, false);
}

static Status cmd_rotate_view(const CommandContext *cc) {
    Editor *ed = cc->ed;
    return editor_focus_window(ed, ed->windows[layout_next(&ed->layout, cc->window->node)]);
}

// Goes to the window across this one's edge on the `direction` side, if
// there is one.
static Status jump_view(const CommandContext *cc, LayoutDirection direction) {
    Window *beside = editor_window_beside(cc->ed, direction);
    return beside ? editor_focus_window(cc->ed, beside) : CX_OK;
}

// Changes places with the window across this one's edge on the `direction`
// side, if there is one, and stays in it.
static Status swap_view(const CommandContext *cc, LayoutDirection direction) {
    Window *beside = editor_window_beside(cc->ed, direction);
    if (beside) layout_swap(&cc->ed->layout, cc->window->node, beside->node);
    return CX_OK;
}

static Status cmd_swap_view_left(const CommandContext *cc) {
    return swap_view(cc, LAYOUT_LEFT);
}

static Status cmd_swap_view_down(const CommandContext *cc) {
    return swap_view(cc, LAYOUT_DOWN);
}

static Status cmd_swap_view_up(const CommandContext *cc) {
    return swap_view(cc, LAYOUT_UP);
}

static Status cmd_swap_view_right(const CommandContext *cc) {
    return swap_view(cc, LAYOUT_RIGHT);
}

static Status cmd_goto_file(const CommandContext *cc) {
    return goto_file_open(cc->ed, GOTO_FILE_HERE);
}

static Status cmd_goto_file_hsplit(const CommandContext *cc) {
    return goto_file_open(cc->ed, GOTO_FILE_BELOW);
}

static Status cmd_goto_file_vsplit(const CommandContext *cc) {
    return goto_file_open(cc->ed, GOTO_FILE_BESIDE);
}

static Status cmd_jump_view_left(const CommandContext *cc) {
    return jump_view(cc, LAYOUT_LEFT);
}

static Status cmd_jump_view_down(const CommandContext *cc) {
    return jump_view(cc, LAYOUT_DOWN);
}

static Status cmd_jump_view_up(const CommandContext *cc) {
    return jump_view(cc, LAYOUT_UP);
}

static Status cmd_jump_view_right(const CommandContext *cc) {
    return jump_view(cc, LAYOUT_RIGHT);
}

// The columns or rows a window grows or shrinks by when no count is given.
#define WINDOW_RESIZE_STEP 4

// Grows the window being edited, across or down, by the count or by
// WINDOW_RESIZE_STEP; shrinks it for a negative `sign`.
static Status resize_window(const CommandContext *cc, bool across, i32 sign) {
    isize by = cc->count > 0 ? num_min(cc->count, 10000) : WINDOW_RESIZE_STEP;
    editor_resize_window(cc->ed, across, (i32)by * sign);
    return CX_OK;
}

static Status cmd_window_wider(const CommandContext *cc) {
    return resize_window(cc, true, 1);
}

static Status cmd_window_narrower(const CommandContext *cc) {
    return resize_window(cc, true, -1);
}

static Status cmd_window_taller(const CommandContext *cc) {
    return resize_window(cc, false, 1);
}

static Status cmd_window_shorter(const CommandContext *cc) {
    return resize_window(cc, false, -1);
}

static Status cmd_window_even(const CommandContext *cc) {
    layout_even(&cc->ed->layout);
    return CX_OK;
}

static Status cmd_wclose(const CommandContext *cc) {
    if (cc->ed->layout.window_count == 1) {
        editor_message(cc->ed, true, "This is the only window (:q quits)");
        return CX_OK;
    }
    return editor_close_window(cc->ed, cc->window);
}

static Status cmd_wonly(const CommandContext *cc) {
    Editor *ed = cc->ed;
    isize i;
    for (i = 0; i < LAYOUT_NODES_MAX; i++) {
        if (ed->windows[i] && ed->windows[i] != cc->window) {
            TRY(editor_close_window(ed, ed->windows[i]));
        }
    }
    return CX_OK;
}

// ---------------------------------------------------------------------------
// Not there yet
// ---------------------------------------------------------------------------

// For unbinding a key in configuration: a binding that does nothing.
static Status cmd_no_op(const CommandContext *cc) {
    (void)cc;
    return CX_OK;
}

// Leaves the doing to the application, which owns the terminal.
static Status cmd_suspend(const CommandContext *cc) {
    cc->ed->suspend = true;
    return CX_OK;
}

// Bound to the keys of features that do not exist yet, so that pressing one
// says so instead of doing nothing, or something else.
static Status cmd_not_implemented(const CommandContext *cc) {
    Editor *ed = cc->ed;
    StrBuf keys;
    strbuf_init(&keys, cc->scratch);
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
    {"move_visual_line_up", cmd_move_visual_line_up, "Move up a screen row"},
    {"move_visual_line_down", cmd_move_visual_line_down, "Move down a screen row"},
    {"next_word_start", cmd_next_word_start, "Next word start"},
    {"prev_word_start", cmd_prev_word_start, "Previous word start"},
    {"next_word_end", cmd_next_word_end, "Next word end"},
    {"next_long_word_start", cmd_next_long_word_start, "Next WORD start"},
    {"prev_long_word_start", cmd_prev_long_word_start, "Previous WORD start"},
    {"next_long_word_end", cmd_next_long_word_end, "Next WORD end"},
    {"next_subword_start", cmd_next_subword_start, "Next sub-word start"},
    {"prev_subword_start", cmd_prev_subword_start, "Previous sub-word start"},
    {"next_subword_end", cmd_next_subword_end, "Next sub-word end"},
    {"goto_next_paragraph", cmd_goto_next_paragraph, "Next paragraph"},
    {"goto_prev_paragraph", cmd_goto_prev_paragraph, "Previous paragraph"},
    {"find_next_char", cmd_find_next_char, "Select to next char"},
    {"find_till_char", cmd_find_till_char, "Select till next char"},
    {"find_prev_char", cmd_find_prev_char, "Select to previous char"},
    {"till_prev_char", cmd_till_prev_char, "Select till previous char"},
    {"repeat_last_motion", cmd_repeat_last_motion, "Repeat last find"},
    {"match_brackets", cmd_match_brackets, "Go to matching bracket"},
    {"goto_line_start", cmd_goto_line_start, "Go to line start"},
    {"goto_line_end", cmd_goto_line_end, "Go to line end"},
    {"goto_first_nonblank", cmd_goto_first_nonblank, "Go to first non-blank"},
    {"goto_file_start", cmd_goto_file_start, "Go to file start"},
    {"goto_word", cmd_goto_word, "Jump to word by label"},
    {"flash", cmd_flash, "Jump to text by label"},
    {"goto_last_line", cmd_goto_last_line, "Go to last line"},
    {"goto_line", cmd_goto_line, "Go to line"},
    {"goto_column", cmd_goto_column, "Go to column"},
    {"goto_window_top", cmd_goto_window_top, "Go to screen top"},
    {"goto_window_center", cmd_goto_window_center, "Go to screen middle"},
    {"goto_window_bottom", cmd_goto_window_bottom, "Go to screen bottom"},
    // Scrolling
    {"page_up", cmd_page_up, "Page up"},
    {"page_down", cmd_page_down, "Page down"},
    {"half_page_up", cmd_half_page_up, "Half page up"},
    {"half_page_down", cmd_half_page_down, "Half page down"},
    {"align_view_center", cmd_align_view_center, "Center cursor line"},
    {"align_view_top", cmd_align_view_top, "Cursor line to top"},
    {"align_view_bottom", cmd_align_view_bottom, "Cursor line to bottom"},
    {"align_view_middle", cmd_align_view_middle, "Center cursor column"},
    {"scroll_up", cmd_scroll_up, "Scroll up"},
    {"scroll_down", cmd_scroll_down, "Scroll down"},
    {"toggle_soft_wrap", cmd_toggle_soft_wrap, "Toggle soft line wrap"},
    // Selection
    {"collapse_selection", cmd_collapse_selection, "Collapse selection"},
    {"flip_selections", cmd_flip_selections, "Flip selections"},
    {"ensure_selections_forward", cmd_ensure_selections_forward, "Make selections forward"},
    {"extend_line_below", cmd_extend_line_below, "Select line, extend down"},
    {"extend_to_line_bounds", cmd_extend_to_line_bounds, "Extend to whole lines"},
    {"shrink_to_line_bounds", cmd_shrink_to_line_bounds, "Shrink to whole lines"},
    {"select_all", cmd_select_all, "Select all"},
    {"keep_primary_selection", cmd_keep_primary_selection, "Keep primary selection"},
    {"remove_primary_selection", cmd_remove_primary_selection, "Remove primary selection"},
    {"rotate_selections_forward", cmd_rotate_selections_forward, "Next primary selection"},
    {"rotate_selections_backward", cmd_rotate_selections_backward, "Previous primary selection"},
    {"merge_selections", cmd_merge_selections, "Merge all into one selection"},
    {"merge_consecutive_selections", cmd_merge_consecutive_selections, "Merge touching selections"},
    {"rotate_selection_contents_forward", cmd_rotate_selection_contents_forward,
     "Rotate contents forward"},
    {"rotate_selection_contents_backward", cmd_rotate_selection_contents_backward,
     "Rotate contents backward"},
    {"align_selections", cmd_align_selections, "Align selections"},
    {"split_selection_on_newline", cmd_split_selection_on_newline, "Split on newlines"},
    {"trim_selections", cmd_trim_selections, "Trim selections"},
    {"copy_selection_on_next_line", cmd_copy_selection_on_next_line, "Copy selection down"},
    {"copy_selection_on_prev_line", cmd_copy_selection_on_prev_line, "Copy selection up"},
    {"select_mode", cmd_select_mode, "Toggle select mode"},
    // Modes
    {"insert_mode", cmd_insert_mode, "Insert before"},
    {"append_mode", cmd_append_mode, "Insert after"},
    {"insert_at_line_start", cmd_insert_at_line_start, "Insert at line start"},
    {"append_at_line_end", cmd_append_at_line_end, "Insert at line end"},
    {"open_below", cmd_open_below, "Open line below"},
    {"open_above", cmd_open_above, "Open line above"},
    {"add_newline_below", cmd_add_newline_below, "Add blank line below"},
    {"add_newline_above", cmd_add_newline_above, "Add blank line above"},
    {"normal_mode", cmd_normal_mode, "Normal mode"},
    {"command_mode", cmd_command_mode, "Command line"},
    {"goto_next_buffer", cmd_goto_next_buffer, "Next buffer"},
    {"goto_previous_buffer", cmd_goto_previous_buffer, "Previous buffer"},
    {"goto_last_accessed_file", cmd_goto_last_accessed_file, "Last used buffer"},
    {"goto_last_modified_buffer", cmd_goto_last_modified_buffer, "Last changed buffer"},
    {"sticky_view_mode", cmd_sticky_view_mode, "Stay in view keys"},
    {"sticky_prefix", cmd_sticky_prefix, "Stay in the next prefix"},
    {"jump_backward", cmd_jump_backward, "Jump back"},
    {"jump_forward", cmd_jump_forward, "Jump forward"},
    {"save_selection", cmd_save_selection, "Save to jump list"},
    {"goto_last_modification", cmd_goto_last_modification, "Go to last change"},
    {"select_textobject_around", cmd_select_textobject_around, "Select around object"},
    {"select_textobject_inside", cmd_select_textobject_inside, "Select inside object"},
    {"surround_add", cmd_surround_add, "Add surround"},
    {"surround_delete", cmd_surround_delete, "Delete surround"},
    {"surround_replace", cmd_surround_replace, "Replace surround"},
    {"goto_next_function", cmd_goto_next_function, "Next function"},
    {"goto_prev_function", cmd_goto_prev_function, "Previous function"},
    {"goto_next_class", cmd_goto_next_class, "Next type"},
    {"goto_prev_class", cmd_goto_prev_class, "Previous type"},
    {"goto_next_parameter", cmd_goto_next_parameter, "Next parameter"},
    {"goto_prev_parameter", cmd_goto_prev_parameter, "Previous parameter"},
    {"goto_next_comment", cmd_goto_next_comment, "Next comment"},
    {"goto_prev_comment", cmd_goto_prev_comment, "Previous comment"},
    {"goto_next_test", cmd_goto_next_test, "Next test"},
    {"goto_prev_test", cmd_goto_prev_test, "Previous test"},
    {"goto_next_entry", cmd_goto_next_entry, "Next list entry"},
    {"goto_prev_entry", cmd_goto_prev_entry, "Previous list entry"},
    {"goto_next_markup", cmd_goto_next_markup, "Next markup element"},
    {"goto_prev_markup", cmd_goto_prev_markup, "Previous markup element"},
    {"goto_next_diagnostic", cmd_goto_next_diagnostic, "Next diagnostic"},
    {"goto_prev_diagnostic", cmd_goto_prev_diagnostic, "Previous diagnostic"},
    {"goto_first_diagnostic", cmd_goto_first_diagnostic, "First diagnostic"},
    {"goto_last_diagnostic", cmd_goto_last_diagnostic, "Last diagnostic"},
    {"goto_next_change", cmd_goto_next_change, "Next change"},
    {"goto_prev_change", cmd_goto_prev_change, "Previous change"},
    {"goto_first_change", cmd_goto_first_change, "First change"},
    {"goto_last_change", cmd_goto_last_change, "Last change"},
    {"reset_diff_change", cmd_reset_diff_change, "Reset change to HEAD"},
    {"blame_line", vcs_blame_line, "Who changed the line last"},
    {"diagnostics_picker", cmd_diagnostics_picker, "File diagnostics"},
    {"workspace_diagnostics_picker", cmd_workspace_diagnostics_picker, "All diagnostics"},
    {"diagnostic_related", language_servers_related, "Related places"},
    {"select_references_to_symbol_under_cursor", cmd_select_references,
     "Select symbol references"},
    {"format_selections", language_servers_format_selections, "Format selections"},
    {"goto_definition", cmd_goto_definition, "Go to definition"},
    {"goto_declaration", cmd_goto_declaration, "Go to declaration"},
    {"goto_type_definition", cmd_goto_type_definition, "Go to type definition"},
    {"goto_implementation", cmd_goto_implementation, "Go to implementation"},
    {"goto_reference", cmd_goto_reference, "Go to references"},
    {"incoming_calls", cmd_incoming_calls, "Incoming calls"},
    {"outgoing_calls", cmd_outgoing_calls, "Outgoing calls"},
    {"hover", language_servers_hover, "Show hover info"},
    {"symbol_picker", language_servers_document_symbols, "File symbols"},
    {"workspace_symbol_picker", language_servers_workspace_symbols, "Project symbols"},
    {"rename_symbol", language_servers_rename_symbol, "Rename symbol"},
    {"code_action", language_servers_code_actions, "Code actions"},
    {"code_lens", language_servers_code_lens, "Run code lens"},
    {"code_lens_picker", language_servers_code_lens_picker, "Code lenses"},
    {"signature_help", language_servers_signature_help, "Signature help"},
    {"popup_scroll_down", popup_scroll_down, "Popup scroll down"},
    {"popup_scroll_up", popup_scroll_up, "Popup scroll up"},
    {"popup_close", popup_close, "Close popup"},
    {"completion", language_servers_complete, "Complete word"},
    {"menu_next", menu_next, "Menu next"},
    {"menu_previous", menu_previous, "Menu previous"},
    {"menu_accept", menu_accept, "Menu accept"},
    {"menu_close", menu_close, "Close menu"},
    {"snippet_next", snippet_session_next, "Next tab stop"},
    {"snippet_previous", snippet_session_previous, "Previous tab stop"},
    {"expand_selection", cmd_expand_selection, "Expand to parent node"},
    {"shrink_selection", cmd_shrink_selection, "Shrink to child node"},
    {"select_next_sibling", cmd_select_next_sibling, "Select next sibling"},
    {"select_prev_sibling", cmd_select_prev_sibling, "Select previous sibling"},
    {"select_all_siblings", cmd_select_all_siblings, "Select all siblings"},
    {"select_all_children", cmd_select_all_children, "Select all children"},
    {"move_parent_node_end", cmd_move_parent_node_end, "Go to parent node end"},
    {"move_parent_node_start", cmd_move_parent_node_start, "Go to parent node start"},
    {"record_macro", cmd_record_macro, "Record macro"},
    {"replay_macro", cmd_replay_macro, "Replay macro"},
    {"repeat_last_insert", cmd_repeat_last_insert, "Repeat last insert"},
    {"file_picker", cmd_file_picker, "Find file"},
    {"file_picker_in_current_directory", cmd_file_picker_in_current_directory,
     "Find file in directory"},
    {"changed_file_picker", vcs_open_changed_files, "Changed files"},
    {"buffer_picker", cmd_buffer_picker, "Buffers"},
    {"jump_picker", jump_picker_open, "Jump list"},
    {"register_picker", register_picker_open, "Registers"},
    {"recent_files", recent_files_picker_open, "Recent files"},
    {"mark_set", mark_picker_set, "Set a mark"},
    {"mark_go", mark_picker_go, "Go to a mark"},
    {"mark_picker", mark_picker_open, "Marks"},
    {"save_buffer", command_save_buffer, "Save buffer"},
    {"close_buffer", command_close_buffer, "Close current buffer"},
    {"close_other_buffers", command_close_other_buffers, "Close other buffers"},
    {"open_config", command_open_config, "Open configuration"},
    {"command_palette", palette_open, "Command palette"},
    {"last_picker", cmd_last_picker, "Reopen last picker"},
    {"goto_file", cmd_goto_file, "Open file under selection"},
    {"picker_next", cmd_picker_next, "Next item"},
    {"picker_previous", cmd_picker_previous, "Previous item"},
    {"picker_page_down", cmd_picker_page_down, "Page down"},
    {"picker_page_up", cmd_picker_page_up, "Page up"},
    {"picker_first", cmd_picker_first, "First item"},
    {"picker_last", cmd_picker_last, "Last item"},
    {"picker_accept", cmd_picker_accept, "Accept item"},
    {"picker_accept_vsplit", cmd_picker_accept_vsplit, "Open in split right"},
    {"picker_accept_hsplit", cmd_picker_accept_hsplit, "Open in split down"},
    {"picker_cancel", cmd_picker_cancel, "Close picker"},
    {"picker_delete_char", cmd_picker_delete_char, "Delete char"},
    {"picker_clear", cmd_picker_clear, "Clear input"},
    {"picker_close_buffer", cmd_picker_close_buffer, "Close buffer"},
    {"picker_toggle_mark", cmd_picker_toggle_mark, "Mark item"},
    {"picker_mark_all", cmd_picker_mark_all, "Mark or unmark all"},
    {"picker_toggle_hidden", file_picker_toggle_hidden, "Toggle hidden files"},
    {"picker_toggle_preview", cmd_picker_toggle_preview, "Toggle preview"},
    {"search", cmd_search, "Search forward"},
    {"global_search", cmd_global_search, "Search project"},
    {"global_search_in_current_directory", cmd_global_search_in_current_directory,
     "Search directory"},
    {"rsearch", cmd_rsearch, "Search backward"},
    {"search_next", cmd_search_next, "Next match"},
    {"search_prev", cmd_search_prev, "Previous match"},
    {"search_selection", cmd_search_selection, "Search selection"},
    {"search_selection_detect_word_boundaries", cmd_search_selection_words,
     "Search selection as word"},
    {"select_regex", cmd_select_regex, "Select regex matches"},
    {"split_selection", cmd_split_selection, "Split on regex"},
    {"keep_selections", cmd_keep_selections, "Keep matching selections"},
    {"remove_selections", cmd_remove_selections, "Remove matching selections"},
    {"shell_pipe", cmd_shell_pipe, "Pipe through command"},
    {"shell_pipe_to", cmd_shell_pipe_to, "Pipe to command"},
    {"shell_insert_output", cmd_shell_insert_output, "Insert command output"},
    {"shell_append_output", cmd_shell_append_output, "Append command output"},
    {"shell_keep_pipe", cmd_shell_keep_pipe, "Keep if command succeeds"},
    {"shell_cancel", shell_cancel, "Cancel shell commands"},
    {"prompt_accept", cmd_prompt_accept, "Run command line"},
    {"prompt_cancel", cmd_prompt_cancel, "Close command line"},
    {"prompt_delete_char", cmd_prompt_delete_char, "Delete char"},
    {"prompt_clear", cmd_prompt_clear, "Clear command line"},
    {"prompt_history_older", cmd_prompt_history_older, "Older history"},
    {"prompt_history_newer", cmd_prompt_history_newer, "Newer history"},
    {"prompt_complete", cmd_prompt_complete, "Complete"},
    {"prompt_complete_previous", cmd_prompt_complete_previous, "Complete previous"},
    {"input_insert_register", cmd_input_insert_register, "Insert register"},
    {"input_cursor_left", cmd_input_cursor_left, "Cursor left"},
    {"input_cursor_right", cmd_input_cursor_right, "Cursor right"},
    {"input_cursor_start", cmd_input_cursor_start, "Cursor to start"},
    {"input_cursor_end", cmd_input_cursor_end, "Cursor to end"},
    {"input_delete_char_forward", cmd_input_delete_char_forward, "Delete char forward"},
    {"input_delete_word_backward", cmd_input_delete_word_backward, "Delete word backward"},
    {"input_delete_to_end", cmd_input_delete_to_end, "Delete to end"},
    // Editing
    {"delete_selection", cmd_delete_selection, "Delete selection"},
    {"delete_selection_noyank", cmd_delete_selection_noyank, "Delete, keep register"},
    {"change_selection", cmd_change_selection, "Change selection"},
    {"change_selection_noyank", cmd_change_selection_noyank, "Change, keep register"},
    {"replace", cmd_replace, "Replace with char"},
    {"replace_with_yanked", cmd_replace_with_yanked, "Replace with yanked"},
    {"switch_case", cmd_switch_case, "Switch case"},
    {"to_lowercase", cmd_to_lowercase, "Lowercase"},
    {"to_uppercase", cmd_to_uppercase, "Uppercase"},
    {"indent", cmd_indent, "Indent"},
    {"unindent", cmd_unindent, "Unindent"},
    {"reindent", cmd_reindent, "Re-indent lines"},
    {"join_selections", cmd_join_selections, "Join lines"},
    {"toggle_comments", cmd_toggle_comments, "Toggle comment"},
    {"toggle_line_comments", cmd_toggle_line_comments, "Toggle line comment"},
    {"toggle_block_comments", cmd_toggle_block_comments, "Toggle block comment"},
    {"join_selections_space", cmd_join_selections_space, "Join, select spaces"},
    {"increment", cmd_increment, "Increment number"},
    {"decrement", cmd_decrement, "Decrement number"},
    {"yank", cmd_yank, "Yank"},
    {"paste_after", cmd_paste_after, "Paste after"},
    {"paste_before", cmd_paste_before, "Paste before"},
    {"select_register", cmd_select_register, "Select register"},
    {"insert_register", cmd_insert_register, "Insert register"},
    {"yank_to_clipboard", cmd_yank_to_clipboard, "Yank to clipboard"},
    {"yank_main_selection_to_clipboard", cmd_yank_main_selection_to_clipboard,
     "Yank primary to clipboard"},
    {"paste_clipboard_after", cmd_paste_clipboard_after, "Paste clipboard after"},
    {"paste_clipboard_before", cmd_paste_clipboard_before, "Paste clipboard before"},
    {"replace_selections_with_clipboard", cmd_replace_selections_with_clipboard,
     "Replace with clipboard"},
    {"paste_cycle", cmd_paste_cycle, "Paste the next older yank"},
    {"yank_picker", yank_picker_open, "Yank history"},
    {"delete_char_backward", cmd_delete_char_backward, "Delete char backward"},
    {"delete_char_forward", cmd_delete_char_forward, "Delete char forward"},
    {"delete_word_backward", cmd_delete_word_backward, "Delete word backward"},
    {"delete_word_forward", cmd_delete_word_forward, "Delete word forward"},
    {"kill_to_line_start", cmd_kill_to_line_start, "Delete to line start"},
    {"kill_to_line_end", cmd_kill_to_line_end, "Delete to line end"},
    {"insert_newline", cmd_insert_newline, "Insert newline"},
    {"insert_tab", cmd_insert_tab, "Insert tab"},
    {"commit_undo_checkpoint", cmd_commit_undo_checkpoint, "Commit undo checkpoint"},
    // History
    {"undo", cmd_undo, "Undo"},
    {"redo", cmd_redo, "Redo"},
    {"earlier", cmd_earlier, "Earlier text state"},
    {"later", cmd_later, "Later text state"},
    {"suspend", cmd_suspend, "Suspend editor"},
    // Windows
    {"vsplit", cmd_vsplit, "Split right"},
    {"hsplit", cmd_hsplit, "Split down"},
    {"rotate_view", cmd_rotate_view, "Next window"},
    {"jump_view_left", cmd_jump_view_left, "Window left"},
    {"jump_view_down", cmd_jump_view_down, "Window down"},
    {"jump_view_up", cmd_jump_view_up, "Window up"},
    {"jump_view_right", cmd_jump_view_right, "Window right"},
    {"wclose", cmd_wclose, "Close window"},
    {"wonly", cmd_wonly, "Close other windows"},
    {"swap_view_left", cmd_swap_view_left, "Swap window left"},
    {"swap_view_down", cmd_swap_view_down, "Swap window down"},
    {"swap_view_up", cmd_swap_view_up, "Swap window up"},
    {"swap_view_right", cmd_swap_view_right, "Swap window right"},
    {"goto_file_hsplit", cmd_goto_file_hsplit, "Open file in split down"},
    {"goto_file_vsplit", cmd_goto_file_vsplit, "Open file in split right"},
    {"window_wider", cmd_window_wider, "Make window wider"},
    {"window_narrower", cmd_window_narrower, "Make window narrower"},
    {"window_taller", cmd_window_taller, "Make window taller"},
    {"window_shorter", cmd_window_shorter, "Make window shorter"},
    {"window_even", cmd_window_even, "Even out windows"},
    // Dialog
    {"dialog_yes", popup_dialog_yes, "Answer yes"},
    {"dialog_no", popup_dialog_no, "Answer no"},
    {"dialog_accept", popup_dialog_accept, "Choose answer"},
    {"dialog_next", popup_dialog_next, "Next answer"},
    {"dialog_previous", popup_dialog_previous, "Previous answer"},
    // File explorer
    {"explorer_toggle", explorer_toggle, "Toggle file explorer"},
    {"explorer_focus", explorer_focus, "Focus file explorer"},
    {"explorer_reveal", explorer_reveal, "Reveal file in explorer"},
    {"explorer_leave", explorer_leave, "Back to the window"},
    {"explorer_next", explorer_next, "Next entry"},
    {"explorer_previous", explorer_previous, "Previous entry"},
    {"explorer_page_down", explorer_page_down, "Entries page down"},
    {"explorer_page_up", explorer_page_up, "Entries page up"},
    {"explorer_first", explorer_first, "First entry"},
    {"explorer_last", explorer_last, "Last entry"},
    {"explorer_open", explorer_open, "Open file or directory"},
    {"explorer_close_dir", explorer_close_dir, "Close directory"},
    {"explorer_new", explorer_new, "New file or directory"},
    {"explorer_rename", explorer_rename, "Rename entry"},
    {"explorer_delete", explorer_delete, "Delete entry"},
    {"explorer_refresh", explorer_refresh, "Read the tree again"},
    {"explorer_toggle_hidden", explorer_toggle_hidden, "Toggle hidden entries"},
    // Oil directory buffers
    {"oil_parent", oil_parent, "Open parent directory"},
    {"oil_select", oil_select, "Open entry under cursor"},
    {"oil_select_vsplit", oil_select_vsplit, "Open entry in split right"},
    {"oil_select_hsplit", oil_select_hsplit, "Open entry in split down"},
    {"oil_toggle_hidden", oil_toggle_hidden, "Toggle hidden entries in oil"},
    {"oil_help", oil_help, "Show oil key bindings"},
    // Placeholders
    {"no_op", cmd_no_op, "Do nothing"},
    {"not_implemented", cmd_not_implemented, "Not implemented"},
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

// The place in `added` of the command called `name`, removed or not, or -1.
static isize added_find(const CommandRegistry *r, Str name) {
    isize i;
    for (i = 0; i < r->added.len; i++) {
        if (str_eq(str_from_cstr(r->added.items[i].name), name)) return i;
    }
    return -1;
}

Status command_register(Editor *ed, Arena *a, Str name, Str doc, CommandUserFn fn, void *user) {
    CommandRegistry *r = &ed->commands;
    RegisteredCommand c = {NULL, NULL, fn, user, command_find(name)};
    isize at = added_find(r, name), i;
    char *text;

    ASSERT(name.len > 0 && fn);
    if (at >= 0 && r->added.items[at].fn) return CX_ERR_EXISTS;
    for (i = 0; i < r->replaced.len; i++) {
        if (r->replaced.items[i].builtin == c.builtin) return CX_ERR_EXISTS;
    }
    TRY(str_to_cstr(a, doc, &text));
    c.doc = text;
    if (c.builtin >= 0) {
        c.name = COMMANDS[c.builtin].name;
        return ARRAY_PUSH(a, &r->replaced, &c);
    }
    if (at >= 0) {
        c.name = r->added.items[at].name;
        r->added.items[at] = c;
    } else {
        TRY(str_to_cstr(a, name, &text));
        c.name = text;
        TRY(ARRAY_PUSH(a, &r->added, &c));
    }
    return config_command_arrived(ed);
}

Status command_unregister(Editor *ed, Str name) {
    CommandRegistry *r = &ed->commands;
    isize at = added_find(r, name), builtin = command_find(name), i;

    if (at >= 0 && r->added.items[at].fn) {
        r->added.items[at].fn = NULL;
        r->added.items[at].user = NULL;
        r->added.items[at].doc = "";
        return CX_OK;
    }
    for (i = 0; builtin >= 0 && i < r->replaced.len; i++) {
        if (r->replaced.items[i].builtin != builtin) continue;
        r->replaced.items[i] = r->replaced.items[--r->replaced.len];
        return CX_OK;
    }
    return CX_ERR_NOT_FOUND;
}

isize command_lookup(const Editor *ed, Str name) {
    isize found = command_find(name), at;
    if (found >= 0) return found;
    at = added_find(&ed->commands, name);
    return at >= 0 && ed->commands.added.items[at].fn ? command_count() + at : -1;
}

isize command_id_count(const Editor *ed) {
    return command_count() + ed->commands.added.len;
}

// The registered command that id `id` runs, removed or not; NULL for a
// built-in command that stands as it is.
static const RegisteredCommand *registered(const Editor *ed, isize id) {
    const CommandRegistry *r = &ed->commands;
    isize i;
    if (id >= command_count()) return &r->added.items[id - command_count()];
    for (i = 0; i < r->replaced.len; i++) {
        if (r->replaced.items[i].builtin == id) return &r->replaced.items[i];
    }
    return NULL;
}

CommandInfo command_info(const Editor *ed, isize id) {
    const RegisteredCommand *c = registered(ed, id);
    if (!c) return (CommandInfo){COMMANDS[id].name, COMMANDS[id].doc, true, false, false};
    return (CommandInfo){c->name, c->doc, c->fn != NULL, c->builtin >= 0, true};
}

isize command_typed_lookup(const Editor *ed, Str name) {
    isize id = command_lookup(ed, name);
    const RegisteredCommand *c = id >= 0 ? registered(ed, id) : NULL;
    return c && c->fn ? id : -1;
}

// Runs the command with id `id` in the context given.
static Status run_in(const CommandContext *cc, isize id) {
    const RegisteredCommand *c = registered(cc->ed, id);

    ASSERT(c || (id >= 0 && id < command_count()));
    if (!c) return COMMANDS[id].fn(cc);
    if (!c->fn) {
        editor_message(cc->ed, true, "There is no command called '%s'", c->name);
        return CX_ERR_NOT_FOUND;
    }
    return c->fn(cc, c->user);
}

Status command_run_counted(Editor *ed, isize id, isize count) {
    CommandContext cc = command_context(ed);
    cc.count = count;
    cc.register_name = 0;
    return run_in(&cc, id);
}

Status command_run(Editor *ed, isize id) {
    CommandContext cc = command_context(ed);
    return run_in(&cc, id);
}

Status command_run_typed(Editor *ed, isize id, Str argument) {
    CommandContext cc = command_context(ed);
    cc.argument = argument;
    return run_in(&cc, id);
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
#define U (1U << (u32)KEYMAP_POPUP)
#define H (1U << (u32)KEYMAP_SHELL)
#define M (1U << (u32)KEYMAP_MENU)
#define T (1U << (u32)KEYMAP_SNIPPET)
#define Q (1U << (u32)KEYMAP_DIALOG)
#define X (1U << (u32)KEYMAP_EXPLORER)
#define O (1U << (u32)KEYMAP_OIL)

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
    {N | V, "] w", "next_subword_start"},
    {N | V, "[ w", "prev_subword_start"},
    {N | V, "] W", "next_subword_end"},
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
    {N | V, "g w", "goto_word"},
    {N | V, "g e", "goto_last_line"},
    {N | V, "g h", "goto_line_start"},
    {N | V, "g l", "goto_line_end"},
    {N | V, "g f", "goto_file"},
    {N | V, "space f o", "goto_file"},
    {N | V, "g .", "goto_last_modification"},
    {N | V, "g s", "goto_first_nonblank"},
    {N | V, "g t", "goto_window_top"},
    {N | V, "g c", "goto_window_center"},
    {N | V, "g b", "goto_window_bottom"},
    {N | V, "g j", "move_visual_line_down"},
    {N | V, "g k", "move_visual_line_up"},
    {N | V, "g |", "goto_column"},

    // --- Match mode ---
    {N | V, "m m", "match_brackets"},

    // --- View mode ---
    {N | V, "z z", "align_view_center"},
    {N | V, "z c", "align_view_center"},
    {N | V, "z m", "align_view_middle"},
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
    {N | V, "z space", "half_page_down"},
    {N | V, "z backspace", "half_page_up"},
    {N | V, "z /", "search"},
    {N | V, "z ?", "rsearch"},
    {N | V, "z n", "search_next"},
    {N | V, "z N", "search_prev"},
    {N | V, "z w", "toggle_soft_wrap"},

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
    {N | V, "A-_", "merge_consecutive_selections"},
    {N | V, "A-(", "rotate_selection_contents_backward"},
    {N | V, "A-)", "rotate_selection_contents_forward"},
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
    {N | V, "A-J", "join_selections_space"},
    {N | V, "&", "align_selections"},
    {N | V, "C-a", "increment"},
    {N | V, "C-x", "decrement"},
    {N | V, "] space", "add_newline_below"},
    {N | V, "[ space", "add_newline_above"},
    {N | V, "C-c", "toggle_comments"},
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
    {I, "S-tab", "unindent"},
    {I, "C-s", "commit_undo_checkpoint"},
    {I, "A-s", "signature_help"},
    {I, "C-x", "completion"},

    // --- The command line ---
    {N | V, "\"", "select_register"},
    {I, "C-r", "insert_register"},
    {N | V, "space y", "yank_to_clipboard"},
    {N | V, "space Y", "yank_main_selection_to_clipboard"},
    {N | V, "space p", "paste_clipboard_after"},
    {N | V, "space P", "paste_clipboard_before"},
    {N | V, "space R", "replace_selections_with_clipboard"},
    {N | V, "A-y", "paste_cycle"},
    {N | V, "space s y", "yank_picker"},
    {N | V, "space c c", "toggle_comments"},
    {N | V, "space c b", "toggle_block_comments"},
    {N | V, "space c l", "toggle_line_comments"},

    {N | V, "g n", "goto_next_buffer"},
    {N | V, "space b n", "goto_next_buffer"},
    {N | V, "g p", "goto_previous_buffer"},
    {N | V, "space b p", "goto_previous_buffer"},
    {N | V, "g a", "goto_last_accessed_file"},
    {N | V, "space b a", "goto_last_accessed_file"},
    {N | V, "g m", "goto_last_modified_buffer"},
    {N | V, "Z", "sticky_view_mode"},

    {N | V, "C-o", "jump_backward"},
    {N | V, "C-i", "jump_forward"},
    {N | V, "tab", "jump_forward"},
    {N | V, "C-s", "save_selection"},
    {N | V, "C-z", "suspend"},

    {N | V, "Q", "record_macro"},
    {N | V, "q", "replay_macro"},
    {N | V, ".", "repeat_last_insert"},

    // The files of the project, and those below the current directory.
    {N | V, "space f f", "file_picker"},
    {N | V, "space f d", "file_picker_in_current_directory"},
    {N | V, "space g g", "changed_file_picker"},
    {N | V, "space b b", "buffer_picker"},
    {N | V, "space /", "global_search"},
    {N | V, "space s g", "global_search"},
    {N | V, "space s d", "global_search_in_current_directory"},
    {N | V, "space s j", "jump_picker"},
    {N | V, "space s r", "register_picker"},
    {N | V, "space b w", "save_buffer"},
    {N | V, "space b d", "close_buffer"},
    {N | V, "space b o", "close_other_buffers"},
    {N | V, "space f c", "open_config"},
    {N | V, "space f r", "recent_files"},
    {N | V, "space m m", "mark_set"},
    {N | V, "space m g", "mark_go"},
    {N | V, "space m l", "mark_picker"},
    {N | V, "space '", "last_picker"},
    {N | V, "space ?", "command_palette"},
    {N | V, "space space", "command_palette"},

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
    {N | V, "] p", "goto_next_paragraph"},
    {N | V, "[ p", "goto_prev_paragraph"},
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
    {N | V, "] e", "goto_next_entry"},
    {N | V, "[ e", "goto_prev_entry"},
    {N | V, "] x", "goto_next_markup"},
    {N | V, "[ x", "goto_prev_markup"},
    {N | V, "] d", "goto_next_diagnostic"},
    {N | V, "space d n", "goto_next_diagnostic"},
    {N | V, "[ d", "goto_prev_diagnostic"},
    {N | V, "space d p", "goto_prev_diagnostic"},
    {N | V, "[ D", "goto_first_diagnostic"},
    {N | V, "] D", "goto_last_diagnostic"},
    {N | V, "] g", "goto_next_change"},
    {N | V, "space g n", "goto_next_change"},
    {N | V, "[ g", "goto_prev_change"},
    {N | V, "space g p", "goto_prev_change"},
    {N | V, "[ G", "goto_first_change"},
    {N | V, "] G", "goto_last_change"},
    {N | V, "space g r", "reset_diff_change"},
    {N | V, "space g b", "blame_line"},
    {N | V, "g d", "goto_definition"},
    {N | V, "g D", "goto_declaration"},
    {N | V, "g y", "goto_type_definition"},
    {N | V, "g i", "goto_implementation"},
    {N | V, "g r", "goto_reference"},
    {N | V, "space d d", "diagnostics_picker"},
    {N | V, "space d D", "workspace_diagnostics_picker"},
    {N | V, "space d r", "diagnostic_related"},
    {N | V, "space c h", "select_references_to_symbol_under_cursor"},
    {N | V, "=", "format_selections"},
    {N | V, "space c f", "format_selections"},
    {N | V, "space c i", "reindent"},
    {N | V, "K", "hover"},
    {N | V, "space s s", "symbol_picker"},
    {N | V, "space s S", "workspace_symbol_picker"},
    {N | V, "space c r", "rename_symbol"},
    {N | V, "space c a", "code_action"},
    {N | V, "space c C i", "incoming_calls"},
    {N | V, "space c C o", "outgoing_calls"},
    {N | V, "space c L l", "code_lens"},
    {N | V, "space c L p", "code_lens_picker"},

    // While a popup is shown, ahead of the mode's keys.
    {U, "C-d", "popup_scroll_down"},
    {U, "pagedown", "popup_scroll_down"},
    {U, "C-u", "popup_scroll_up"},
    {U, "pageup", "popup_scroll_up"},
    {U, "esc", "popup_close"},

    // The shell. While its commands run, its keys come ahead of the mode's.
    {N | V, "|", "shell_pipe"},
    {N | V, "A-|", "shell_pipe_to"},
    {N | V, "!", "shell_insert_output"},
    {N | V, "A-!", "shell_append_output"},
    {N | V, "$", "shell_keep_pipe"},
    {H, "esc", "shell_cancel"},
    {H, "C-c", "shell_cancel"},
    // While a menu is shown in insert mode, ahead of the mode's keys.
    {M, "down", "menu_next"},
    {M, "C-n", "menu_next"},
    {M, "tab", "menu_next"},
    {M, "up", "menu_previous"},
    {M, "C-p", "menu_previous"},
    {M, "S-tab", "menu_previous"},
    {M, "enter", "menu_accept"},
    {M, "C-c", "menu_close"},
    // While a snippet is filled in, after the menu's keys: a menu that is up
    // keeps tab and S-tab.
    {T, "tab", "snippet_next"},
    {T, "S-tab", "snippet_previous"},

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
    {K, "C-v", "picker_accept_vsplit"},
    {K, "C-s", "picker_accept_hsplit"},
    {K, "esc", "picker_cancel"},
    {K, "C-c", "picker_cancel"},
    {K, "backspace", "picker_delete_char"},
    {K, "C-h", "picker_delete_char"},
    {K, "C-l", "picker_clear"},
    {K, "C-x", "picker_close_buffer"},
    {K, "C-space", "picker_toggle_mark"},
    {K, "A-a", "picker_mark_all"},
    {K, "A-h", "picker_toggle_hidden"},
    {K, "C-t", "picker_toggle_preview"},

    {N | V, "/", "search"},
    {N | V, "?", "rsearch"},
    {N | V, "n", "search_next"},
    {N | V, "N", "search_prev"},
    {N | V, "*", "search_selection_detect_word_boundaries"},
    {N | V, "A-*", "search_selection"},
    {N | V, "s", "flash"},
    {N | V, "A-/", "select_regex"},
    {N | V, "S", "split_selection"},
    {N | V, "A-k", "keep_selections"},
    {N | V, "A-K", "remove_selections"},

    {P, "enter", "prompt_accept"},
    {P, "esc", "prompt_cancel"},
    {P, "C-c", "prompt_cancel"},
    {P, "backspace", "prompt_delete_char"},
    {P, "C-h", "prompt_delete_char"},
    {P, "C-u", "prompt_clear"},
    {P, "home", "input_cursor_start"},
    {P, "end", "input_cursor_end"},
    {P, "C-d", "input_delete_char_forward"},
    {P, "up", "prompt_history_older"},
    {P, "C-p", "prompt_history_older"},
    {P, "down", "prompt_history_newer"},
    {P, "C-n", "prompt_history_newer"},
    {P, "tab", "prompt_complete"},
    {P, "S-tab", "prompt_complete_previous"},

    // Editing the line typed in, the same in both. The picker keeps home,
    // end and C-d for its list.
    {P | K, "left", "input_cursor_left"},
    {P | K, "C-b", "input_cursor_left"},
    {P | K, "right", "input_cursor_right"},
    {P | K, "C-f", "input_cursor_right"},
    {P | K, "C-a", "input_cursor_start"},
    {P | K, "C-e", "input_cursor_end"},
    {P | K, "del", "input_delete_char_forward"},
    {P | K, "C-w", "input_delete_word_backward"},
    {P | K, "A-backspace", "input_delete_word_backward"},
    {P | K, "C-k", "input_delete_to_end"},
    {P | K, "C-r", "input_insert_register"},

    // --- Windows: C-w and space w are the same ---
    {N | V, "C-w w", "rotate_view"},
    {N | V, "C-w C-w", "rotate_view"},
    {N | V, "C-w v", "vsplit"},
    {N | V, "C-w C-v", "vsplit"},
    {N | V, "C-w s", "hsplit"},
    {N | V, "C-w C-s", "hsplit"},
    {N | V, "C-w h", "jump_view_left"},
    {N | V, "C-w C-h", "jump_view_left"},
    {N | V, "C-w left", "jump_view_left"},
    {N | V, "C-w j", "jump_view_down"},
    {N | V, "C-w C-j", "jump_view_down"},
    {N | V, "C-w down", "jump_view_down"},
    {N | V, "C-w k", "jump_view_up"},
    {N | V, "C-w C-k", "jump_view_up"},
    {N | V, "C-w up", "jump_view_up"},
    {N | V, "C-w l", "jump_view_right"},
    {N | V, "C-w C-l", "jump_view_right"},
    {N | V, "C-w right", "jump_view_right"},
    {N | V, "C-w q", "wclose"},
    {N | V, "C-w C-q", "wclose"},
    {N | V, "C-w o", "wonly"},
    {N | V, "C-w C-o", "wonly"},
    {N | V, "C-w H", "swap_view_left"},
    {N | V, "C-w J", "swap_view_down"},
    {N | V, "C-w K", "swap_view_up"},
    {N | V, "C-w L", "swap_view_right"},
    {N | V, "C-w f", "goto_file_hsplit"},
    {N | V, "C-w F", "goto_file_vsplit"},
    {N | V, "space w w", "rotate_view"},
    {N | V, "space w C-w", "rotate_view"},
    {N | V, "space w v", "vsplit"},
    {N | V, "space w C-v", "vsplit"},
    {N | V, "space w s", "hsplit"},
    {N | V, "space w C-s", "hsplit"},
    {N | V, "space w h", "jump_view_left"},
    {N | V, "space w C-h", "jump_view_left"},
    {N | V, "space w left", "jump_view_left"},
    {N | V, "space w j", "jump_view_down"},
    {N | V, "space w C-j", "jump_view_down"},
    {N | V, "space w down", "jump_view_down"},
    {N | V, "space w k", "jump_view_up"},
    {N | V, "space w C-k", "jump_view_up"},
    {N | V, "space w up", "jump_view_up"},
    {N | V, "space w l", "jump_view_right"},
    {N | V, "space w C-l", "jump_view_right"},
    {N | V, "space w right", "jump_view_right"},
    {N | V, "space w q", "wclose"},
    {N | V, "space w C-q", "wclose"},
    {N | V, "space w o", "wonly"},
    {N | V, "space w C-o", "wonly"},
    {N | V, "space w H", "swap_view_left"},
    {N | V, "space w J", "swap_view_down"},
    {N | V, "space w K", "swap_view_up"},
    {N | V, "space w L", "swap_view_right"},
    {N | V, "space w f", "goto_file_hsplit"},
    {N | V, "space w F", "goto_file_vsplit"},
    {N | V, "C-w >", "window_wider"},
    {N | V, "C-w <", "window_narrower"},
    {N | V, "C-w +", "window_taller"},
    {N | V, "C-w -", "window_shorter"},
    {N | V, "C-w =", "window_even"},
    {N | V, "space w >", "window_wider"},
    {N | V, "space w <", "window_narrower"},
    {N | V, "space w +", "window_taller"},
    {N | V, "space w -", "window_shorter"},
    {N | V, "space w =", "window_even"},

    // While a question is asked: these keys and no others.
    {Q, "y", "dialog_yes"},
    {Q, "n", "dialog_no"},
    {Q, "esc", "dialog_no"},
    {Q, "C-c", "dialog_no"},
    {Q, "enter", "dialog_accept"},
    {Q, "tab", "dialog_next"},
    {Q, "right", "dialog_next"},
    {Q, "l", "dialog_next"},
    {Q, "S-tab", "dialog_previous"},
    {Q, "left", "dialog_previous"},
    {Q, "h", "dialog_previous"},

    // --- The file explorer: space e, and its own keys while it has the focus ---
    {N | V, "space e e", "explorer_toggle"},
    {N | V, "space e f", "explorer_focus"},
    {N | V, "space e r", "explorer_reveal"},
    {X, "j", "explorer_next"},
    {X, "down", "explorer_next"},
    {X, "k", "explorer_previous"},
    {X, "up", "explorer_previous"},
    {X, "C-d", "explorer_page_down"},
    {X, "pagedown", "explorer_page_down"},
    {X, "C-u", "explorer_page_up"},
    {X, "pageup", "explorer_page_up"},
    {X, "g g", "explorer_first"},
    {X, "home", "explorer_first"},
    {X, "G", "explorer_last"},
    {X, "end", "explorer_last"},
    {X, "enter", "explorer_open"},
    {X, "l", "explorer_open"},
    {X, "right", "explorer_open"},
    {X, "h", "explorer_close_dir"},
    {X, "left", "explorer_close_dir"},
    {X, "a", "explorer_new"},
    {X, "r", "explorer_rename"},
    {X, "d", "explorer_delete"},
    {X, "R", "explorer_refresh"},
    {X, "A-h", "explorer_toggle_hidden"},
    {X, "esc", "explorer_leave"},
    {X, "q", "explorer_toggle"},

    // --- Oil directory buffers ---
    {N | V, "-", "oil_parent"},
    {N | V, "space e o", "oil_parent"},
    {O, "enter", "oil_select"},
    {O, "C-s", "oil_select_vsplit"},
    {O, "C-h", "oil_select_hsplit"},
    {O, "A-h", "oil_toggle_hidden"},
    {O, "?", "oil_help"},

    // --- Helix keys whose features are still to come ---
    // Space mode: pickers, language server, clipboard
    {N | V, "space G", "not_implemented"},
};

// What the keys that only lead to more keys are for, per mode like the
// bindings: named in the hints in place of a count of what follows. A group
// is named after its keys are bound.
static const DefaultGroup DEFAULT_GROUPS[] = {
    {N | V, "g", "Goto"},
    {N | V, "z", "View"},
    {N | V, "m", "Match"},
    {N | V, "[", "Previous"},
    {N | V, "]", "Next"},
    {N | V, "space", "Space"},
    {N | V, "C-w", "Window"},
    {N | V, "space w", "Window"},
    {N | V, "space f", "File"},
    {N | V, "space s", "Search"},
    {N | V, "space c", "Code"},
    {N | V, "space c C", "Calls"},
    {N | V, "space c L", "Code lens"},
    {N | V, "space b", "Buffer"},
    {N | V, "space g", "Git"},
    {N | V, "space d", "Diagnostics"},
    {N | V, "space e", "Explorer"},
    {N | V, "space m", "Mark"},
    {X, "g", "Goto"},
};

#undef N
#undef I
#undef V
#undef P
#undef K
#undef U
#undef H
#undef M
#undef T
#undef Q
#undef X
#undef O

isize default_group_count(void) {
    return (isize)ARRAY_COUNT(DEFAULT_GROUPS);
}

const DefaultGroup *default_group_at(isize index) {
    return &DEFAULT_GROUPS[index];
}

isize default_binding_count(void) {
    return (isize)ARRAY_COUNT(DEFAULT_BINDINGS);
}

const DefaultBinding *default_binding_at(isize index) {
    return &DEFAULT_BINDINGS[index];
}
