// Picker: choose one thing from a list by typing a few letters of it.
//
// A picker is a list of items, each a line of text with a number that
// means something to whoever opened it, and a function to call with the
// item chosen. Typing narrows the list to the items that match what has
// been typed (core/fuzzy.h), best first. Words separated by spaces must
// all match, in any order: "cmd ed" finds "src/editor/command.c".
//
// This is one of the editor's ready-made interface parts: a feature (or,
// later, a plugin) supplies items and says what choosing one does, and
// gets the typing, matching, scrolling, drawing and key bindings for
// nothing. The keys are in their own keymap, "picker", and rebindable.
//
// Columns. A picker may lay its items out in named columns (a buffer's
// flags and path, a diagnostic's line, severity and message): each item is
// then one field per column, and the columns are drawn aligned under a row
// of their names. A word of the query is looked for in the columns marked
// `filter`, the best of them counting. `%name` in the query sends the words
// after it, up to the next `%name`, to the column whose name starts with
// `name` alone: in the diagnostics, "%sev err %mes unused" is the errors
// whose message has "unused" in it. A `%` word that names no column is an
// ordinary word.
//
// Marks. In a picker whose items are places (one with `place` set), items
// may be marked; choosing then chooses every marked item, in the order of
// the list as it was given, whether or not it is shown for what is typed.
//
// Matching in the background. With an event loop, a list long enough for
// matching to be felt (PICKER_BACKGROUND_MIN items to look at) is matched
// on a worker thread (picker_filter_soon). The worker is given a copy of
// the items (kept beside the picker and brought up to date with the items
// added since the last time, so each item is copied once), the query and
// the matches it starts from, and makes its list in an arena of its own.
// Until it is back the list in use is the last complete one. A result for a
// query or a list of items that has moved on is dropped; a later key
// cancels the work in progress, as does putting the picker away.
//
// The module is the list and its drawing. Opening one, the keys, and
// calling the function belong to the editor (editor.h, command.c).
#ifndef CELIX_EDITOR_PICKER_H
#define CELIX_EDITOR_PICKER_H

#include "base/base.h"
#include "core/grid.h"
#include "core/line_edit.h"
#include "editor/theme.h"
#include "editor/view.h"
#include "mem/arena.h"
#include "platform/job.h"

typedef struct Editor Editor;

typedef struct PickerItem {
    Str text; // with columns, the fields with PICKER_FIELD_SEP between them
    i64 data; // the opener's: an index, an id, a line number
    bool marked;
} PickerItem;

#define PICKER_COLUMNS_MAX 6
// Between the fields of an item of a picker with columns. A control
// character, which no field holds (picker_add_fields turns them to spaces).
#define PICKER_FIELD_SEP 0x1F

typedef struct PickerColumn {
    const char *name; // a literal: the heading, and what `%name` picks it by
    bool filter;      // the words of a query with no `%name` before them are looked for here
    bool cut_left;    // too wide, it is cut at its start (a path), not its end
} PickerColumn;

// Called with the item chosen, after the picker has closed. The item is
// good until the next key.
typedef Status (*PickerAcceptFn)(Editor *ed, const PickerItem *item);

// Where an item leads, for the preview beside the list (editor/preview.h):
// an open buffer, or a file, and the line there. All zero is nowhere.
typedef struct PickerPlace {
    i32 buffer_id; // the buffer's id; 0 to go by `path`
    Str path;      // with no buffer: the file, as choosing the item would open it
    isize line;    // from 0: the line shown and marked; -1 for the file's top, unmarked
    isize column;  // from 0: byte offset in `line` brought into view
} PickerPlace;

// Says where `item` leads: nowhere if that has gone (a buffer closed since).
// `out->path` may be in the editor's scratch arena. `*out` is written on
// failure too.
typedef Status (*PickerPlaceFn)(Editor *ed, const PickerItem *item, PickerPlace *out);

typedef struct PickerMatch {
    i32 item;  // index into the items
    i32 score; // higher is better
} PickerMatch;

#define PICKER_QUERY_MAX 256

// With fewer items than this to look at, matching is done there and then
// even with an event loop: at about 0.1 us an item (bench/results.md) it
// takes under a millisecond, less than a job's round trip through a worker
// and the loop costs in latency, and the frame shows the answer at once.
#define PICKER_BACKGROUND_MIN 10000

// One matching of a query against a list of items: which items, which of
// the matches there were to start from, and the query. What picker_filter
// does, and what a worker is handed whole.
typedef struct PickerPass {
    const PickerItem *items;
    PickerColumn columns[PICKER_COLUMNS_MAX];
    isize column_count;
    u8 query[PICKER_QUERY_MAX];
    isize query_len;
    // The matches of an earlier query of which this one is a longer form:
    // only they can match it. With the same query they are kept as they are.
    const PickerMatch *old;
    isize old_count;
    bool same_query;
    bool external_query;
    bool glob_terms;
    isize from, to; // the items not looked at for `old`
} PickerPass;

typedef struct Picker Picker;
typedef void (*PickerWakeFn)(void *user);

// The matching in the background, and the copy of the items it works on.
// It lives in an arena of the picker's that picker_begin does not reset, so
// that a job still running when another picker is begun has what it reads.
typedef struct PickerBackground {
    Picker *picker;
    Job *job;
    bool running; // a job is queued or running, or its `done` has yet to run
    // Called on the main thread when a job ends; NULL once nobody waits for it.
    PickerWakeFn wake;
    void *wake_user;
    Status failed; // how the last job failed, until picker_filter_soon says so
    // The copy of the items, in the picker's background arena from
    // `mirror_start` on, made for the items of `generation`.
    u64 generation;
    usize mirror_start;
    PickerItem *mirror;
    isize mirror_count;
    isize mirror_cap;
    // From job_start until `done`, the worker's.
    PickerPass pass;
    Arena work; // the matches the pass started from, then those it made
    PickerMatch *out;
    isize out_count;
    Status status;
} PickerBackground;

struct Picker {
    const char *title;
    PickerAcceptFn accept;

    Arena arena; // the items and their text; reserved when first needed
    PickerItem *items;
    isize count;
    isize cap;
    Str note; // shown with the count: "the first 50000", say
    // An item too wide for the list is cut at its start, not its end: set by
    // pickers of paths, whose last steps are what tells them apart.
    bool cut_left;
    // Words with glob wildcards (`*`, `?`, `[...]`, `{a,b}`) match as path
    // globs (core/glob.h) rather than fuzzy text: set by file pickers.
    bool glob_terms;
    // Choosing an item goes nowhere (it runs a command, say), so the keys
    // that open the choice in a new window refuse: set by such pickers. All
    // the others' choices go to a place in the window being edited, which
    // those keys make a new one first.
    bool no_place;
    // Where each item leads, for the preview; set by the pickers whose items
    // are places in files. Without it there is no preview, and no marks.
    PickerPlaceFn place;
    // Compiled pattern highlighted in the preview pane (ViewOptions.search);
    // owned by whoever opened the picker, and cleared by picker_begin.
    Regex *search;
    void *user; // the opener's own context pointer, cleared by picker_begin
    // When true, items are already filtered by an external search (e.g.
    // ripgrep in global_search): picker_filter keeps all items in arrival
    // order instead of fuzzy-filtering by `query`, and draw_item highlights
    // `external_needle` rather than fuzzy-scattering query bytes.
    bool external_query;
    u8 external_needle[PICKER_QUERY_MAX];
    isize external_needle_len;

    // None: an item is one field, its whole text.
    PickerColumn columns[PICKER_COLUMNS_MAX];
    isize column_count;
    // Of the widest field of each so far, counted with ambiguous-width
    // characters narrow ([0]) and wide ([1]).
    i32 column_width[2][PICKER_COLUMNS_MAX];
    isize marked_count;

    Arena match_arena; // the list in use
    PickerMatch *matches;
    isize match_count;
    isize match_cap;
    isize selected; // index into the matches
    isize top;      // the first match on screen
    bool navigated;          // list cursor moved or item marked since picker_begin
    bool used_default_query; // blank Enter already pasted from the '/' register

    u8 query_buf[PICKER_QUERY_MAX];
    LineEdit query; // over query_buf, from picker_begin on
    // The query the matches were worked out for (a length of -1 when they
    // have not been), and how many of the items they cover: items may be
    // added while the picker is open.
    u8 filtered[PICKER_QUERY_MAX];
    isize filtered_len;
    isize filtered_count;

    // Where a new list of matches is made beside the one in use; when it is
    // complete the two change places.
    Arena work_arena;

    // Counts the lists of items there have been: begun or cleared, a picker
    // has a new one, and what was made for the old one is of no use.
    u64 generation;
    Arena background_arena; // `background`, then its copy of the items
    PickerBackground *background; // NULL until a list is first matched in the background
};

// Empties the picker and gives it a title and a purpose. `title` must be
// a string that lives as long as the picker is open (a literal).
MUST_CHECK Status picker_begin(Picker *p, const char *title, PickerAcceptFn accept);
// Gives a picker just begun its columns, before any item is added; up to
// PICKER_COLUMNS_MAX of them, the names literals.
void picker_set_columns(Picker *p, const PickerColumn *columns, isize count);
// Takes away every item and the note, for a picker whose list is made anew
// as its query changes; the query, title, columns and functions stay.
void picker_clear_items(Picker *p);
// Adds an item. The text is copied. Items may go on being added while the
// picker is open (results arriving from a search): the next picker_filter
// looks only at the new ones, and the item selected stays selected.
MUST_CHECK Status picker_add(Picker *p, Str text, i64 data);
// Adds an item of a picker with columns: one field for each column. The
// fields are copied, with any control character in them made a space.
MUST_CHECK Status picker_add_fields(Picker *p, const Str *fields, i64 data);
// The field of `item` in `column`; empty if it has none there. Without
// columns, field 0 is the whole text.
Str picker_item_field(const PickerItem *item, isize column);
// Sets the note. The text is copied.
MUST_CHECK Status picker_set_note(Picker *p, Str note);
// Sets the needle highlighted in items when `external_query` is true.
void picker_set_external_needle(Picker *p, Str needle);
// Frees the picker's memory. No job of its may be running (picker_running).
void picker_destroy(Picker *p);

// Brings the matches up to date with the items and the query: which items
// match, and in what order. Does nothing if neither has changed since the
// last call, so it is cheap to call before anything that reads the
// matches; the query may change many times between calls (a burst of
// typing, a paste) and is matched once. When the query has only had more
// typed on its end, only the items that matched before are looked at
// again, and when only new items have come, only those. If the query
// changed, the first match becomes the selected one.
//
// With very many items this takes long enough to be felt (see
// bench/results.md): where that matters, use picker_filter_soon.
MUST_CHECK Status picker_filter(Picker *p);

// The same, but with PICKER_BACKGROUND_MIN items or more to look at, on a
// worker thread: the job is started (or, if one is running for what is now
// out of date, cancelled) and this returns at once. When the job ends,
// `wake` is called on the main thread, its matches having been taken in if
// they are still wanted; then call this again. Until the matches are up to
// date, picker_move, picker_selected and picker_render go on using the last
// complete list. Reports, once, how a job before this call failed.
MUST_CHECK Status picker_filter_soon(Picker *p, Loop *loop, PickerWakeFn wake, void *user);
// The result of the job running, if one is, is no longer wanted: it is
// cancelled, and nothing is woken when it ends.
void picker_stop(Picker *p);
// True while a job of the picker's has yet to end: its memory is in use.
bool picker_running(const Picker *p);
// True if the matches are not those of the query and items as they stand.
bool picker_is_matching(const Picker *p);

// Moves the selection `by` matches down (negative: up), going round the
// ends when moving by a single step and stopping at them otherwise.
void picker_move(Picker *p, isize by);
// The item selected, or NULL if nothing matches.
const PickerItem *picker_selected(const Picker *p);
// Marks the item selected, or unmarks it if it is marked.
void picker_toggle_mark(Picker *p);
// Marks every item that matches; if every one of them is marked already,
// unmarks them instead.
void picker_mark_all(Picker *p);

// Rows of the list that fit in the picker drawn `height` rows high.
isize picker_list_rows(const Picker *p, i32 height);

// Draws the picker, with the matches as they stand (bring them up to date
// first), over the rectangle given, scrolling its list so that the
// selection shows, and its query so that the query's cursor shows.
// `*out_cursor` is where the text cursor belongs: the query's cursor.
MUST_CHECK Status picker_render(Picker *p, const Theme *theme, Arena *scratch, Grid *g, i32 x,
                                i32 y, i32 width, i32 height, ViewCursor *out_cursor);

#endif
