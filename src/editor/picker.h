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

typedef struct Editor Editor;

typedef struct PickerItem {
    Str text;
    i64 data; // the opener's: an index, an id, a line number
} PickerItem;

// Called with the item chosen, after the picker has closed. The item is
// good until the next key.
typedef Status (*PickerAcceptFn)(Editor *ed, const PickerItem *item);

// Where an item leads, for the preview beside the list (editor/preview.h):
// an open buffer, or a file, and the line there. All zero is nowhere.
typedef struct PickerPlace {
    i32 buffer_id; // the buffer's id; 0 to go by `path`
    Str path;      // with no buffer: the file, as choosing the item would open it
    isize line;    // from 0: the line shown and marked; -1 for the file's top, unmarked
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

typedef struct Picker {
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
    // Choosing an item goes nowhere (it runs a command, say), so the keys
    // that open the choice in a new window refuse: set by such pickers. All
    // the others' choices go to a place in the window being edited, which
    // those keys make a new one first.
    bool no_place;
    // Where each item leads, for the preview; set by the pickers whose items
    // are places in files. Without it there is no preview.
    PickerPlaceFn place;

    Arena match_arena; // the list in use
    PickerMatch *matches;
    isize match_count;
    isize match_cap;
    isize selected; // index into the matches
    isize top;      // the first match on screen

    u8 query_buf[PICKER_QUERY_MAX];
    LineEdit query; // over query_buf, from picker_begin on
    // The query the matches were worked out for (a length of -1 when they
    // have not been), and how many of the items they cover: items may be
    // added while the picker is open.
    u8 filtered[PICKER_QUERY_MAX];
    isize filtered_len;
    isize filtered_count;

    // A new list of matches being made beside the one in use, a piece at
    // a time (picker_filter_for). When it is complete the two change places.
    Arena work_arena;
    PickerMatch *work;
    isize work_count;
    isize work_cap;
    bool working;
    u8 work_query[PICKER_QUERY_MAX]; // the query it is being made for
    isize work_query_len;
    bool work_same_query; // that is the query of the list in use: only new items are wanted
    isize work_old_at;    // how far through the list in use it has got
    isize work_item_at;   // the first item it has not looked at
} Picker;

// Empties the picker and gives it a title and a purpose. `title` must be
// a string that lives as long as the picker is open (a literal).
MUST_CHECK Status picker_begin(Picker *p, const char *title, PickerAcceptFn accept);
// Takes away every item and the note, for a picker whose list is made anew
// as its query changes; the query, title and functions stay.
void picker_clear_items(Picker *p);
// Adds an item. The text is copied. Items may go on being added while the
// picker is open (results arriving from a search): the next picker_filter
// looks only at the new ones, and the item selected stays selected.
MUST_CHECK Status picker_add(Picker *p, Str text, i64 data);
// Sets the note. The text is copied.
MUST_CHECK Status picker_set_note(Picker *p, Str note);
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
// bench/results.md): where that matters, use picker_filter_for.
MUST_CHECK Status picker_filter(Picker *p);

// The same, a piece at a time: works for about `budget_ns` and returns,
// with `*out_done` saying whether the matches are now up to date. Call it
// again to carry on. Until it is done the matches are the last complete
// list, which picker_move, picker_selected and picker_render go on using;
// if the query changes before it is done, the work so far is dropped and
// it starts on the new query. A budget of 0 is no limit.
MUST_CHECK Status picker_filter_for(Picker *p, u64 budget_ns, bool *out_done);
// True if the matches are not those of the query and items as they stand.
bool picker_is_matching(const Picker *p);

// Moves the selection `by` matches down (negative: up), going round the
// ends when moving by a single step and stopping at them otherwise.
void picker_move(Picker *p, isize by);
// The item selected, or NULL if nothing matches.
const PickerItem *picker_selected(const Picker *p);

// Rows of the list that fit in a picker drawn `height` rows high.
isize picker_list_rows(i32 height);

// Draws the picker, with the matches as they stand (bring them up to date
// first), over the rectangle given, scrolling its list so that the
// selection shows, and its query so that the query's cursor shows.
// `*out_cursor` is where the text cursor belongs: the query's cursor.
MUST_CHECK Status picker_render(Picker *p, const Theme *theme, Arena *scratch, Grid *g, i32 x,
                                i32 y, i32 width, i32 height, ViewCursor *out_cursor);

#endif
