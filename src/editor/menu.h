// Menu: a list at the cursor to choose from while typing, such as what a
// language server offers to complete the word with.
//
// A menu is for a word being typed in insert mode, in the window being
// edited: it starts at `from`, and what has been typed of it since, up to the
// primary cursor, narrows the list to the items that match it (core/fuzzy.h),
// best first. It is put away when the cursor leaves the word, the window or
// insert mode, or nothing matches.
//
// The rows go below the cursor's when they have room for all of them, or more
// room than those above; otherwise above. While it is up, keys go first to its
// own keymap (`[keys.menu]`, the menu_* commands); any key not bound there does
// what it always does, and the menu follows (menu_follow).
//
// A menu may instead be a plain list at the cursor, in any mode (menu_show_list,
// for code actions): not filtered, and put away by any key not of its keymap,
// or when the mode, the window or its buffer changes, or the text does.
//
// The module is the list, its keys and its drawing. Who opens it fills it
// and says what choosing an item does.
#ifndef CELIX_EDITOR_MENU_H
#define CELIX_EDITOR_MENU_H

#include "base/base.h"
#include "core/fuzzy.h"
#include "core/grid.h"
#include "editor/view.h"
#include "mem/arena.h"

typedef struct Editor Editor;
typedef struct CommandContext CommandContext;

// The most rows shown at once, and the widest a row is drawn.
#define MENU_ROWS_MAX 10
#define MENU_WIDTH_MAX 60

typedef struct MenuItem {
    Str label;  // what is shown
    Str filter; // what is matched against what has been typed
    i64 data;   // the opener's: an index
} MenuItem;

// Called with an item: the one chosen, once the menu is put away, or the one
// that has just become the selected one. The item is good until the menu is
// next filled.
typedef Status (*MenuFn)(Editor *ed, const MenuItem *item);

typedef struct MenuMatch {
    i32 item;  // index into the items
    i32 score; // higher is better
} MenuMatch;

typedef struct Menu {
    bool shown;
    MenuFn accept;
    MenuFn selected; // NULL, or told of each item that becomes the selected one
    void *user;      // the opener's own context pointer, cleared by menu_begin

    Arena arena; // the items, their text and `matches`; reserved when first needed
    MenuItem *items;
    isize count;
    isize cap;
    MenuMatch *matches; // the items that match what has been typed, best first
    isize match_count;
    isize chosen; // the selected one, an index into `matches`
    isize top;    // the first match shown

    i32 window;    // the id of the window it is for
    i32 buffer;    // the id of the buffer that window showed
    isize from;    // where the word starts in that buffer's text
    i32 key_state; // the position in the menu keymap
    i32 mode;      // the Mode it was shown in
    // A plain list (menu_show_list), and the document's `changes` when it was
    // shown; not for a word.
    bool listed;
    u64 changes;
    // What had been typed of the word when the matches were worked out; a
    // length of -1 before they first are.
    u8 filtered[FUZZY_PATTERN_MAX];
    isize filtered_len;

    // Where the last frame drew it, for what is shown beside it; a width of 0
    // if it was not drawn.
    i32 x, y, width, height;
} Menu;

// Empties the menu, which is put away, for items to be added. `selected` may be
// NULL.
MUST_CHECK Status menu_begin(Menu *m, MenuFn accept, MenuFn selected);
// Adds an item. The text is copied.
MUST_CHECK Status menu_add(Menu *m, Str label, Str filter, i64 data);
void menu_destroy(Menu *m);

// Shows the items for the word that starts at `from` in the document being
// edited, filtered by what has been typed of it, the first selected. If none
// matches, or the cursor is not in that word, the menu is not shown.
MUST_CHECK Status menu_show(Editor *ed, isize from);
// Shows every item, in the order added, the first selected, at the primary
// cursor of the window being edited, in the mode the editor is in. Nothing is
// shown if there are no items.
MUST_CHECK Status menu_show_list(Editor *ed);
// Puts the menu away, if it is up.
void menu_hide(Editor *ed);

// After anything that may have moved the cursor or changed the text: puts the
// menu away if the cursor has left its word, window or insert mode, and
// otherwise filters it again by what has now been typed.
MUST_CHECK Status menu_follow(Editor *ed);

// The item selected, or NULL if the menu is not up.
const MenuItem *menu_selected_item(const Menu *m);

// Draws the menu, if it is up, beside `f->primary`, the primary cursor's cell
// (nothing if it is not visible), from the column the word starts in, within
// the rows the windows have. A layer entry: see LayerFrame.
MUST_CHECK Status menu_render(Editor *ed, Grid *g, LayerFrame *f);

// Commands.
MUST_CHECK Status menu_next(const CommandContext *cc);
MUST_CHECK Status menu_previous(const CommandContext *cc);
MUST_CHECK Status menu_accept(const CommandContext *cc);
MUST_CHECK Status menu_close(const CommandContext *cc);

#endif
