// Explorer: the files of the working directory as a tree, drawn in the panel
// (editor/panel.h), for opening, creating, renaming and deleting them.
//
// Its root is the working directory as it was when the explorer was shown;
// shown again after a `:cd`, it starts over from the new one. Nothing is read
// before it is first shown. After that a directory is read when it is first
// opened, through file_walk_dir: hidden entries (unless asked for) and what
// the ignore rules leave out are not listed, as in the file picker.
// Directories come first, then files, each in the order of their names'
// bytes; a link to a directory is a directory. A directory closed and opened
// again is not read again; the tree as a whole, each open directory of it, is
// read again when the explorer is shown, after each of its own changes, and on
// explorer_refresh, keeping the row chosen (or the nearest directory above it
// that is still there). Directories are read on the main thread, each into an
// arena of EXPLORER_LIST_BYTES: one with more entries than that holds (some
// tens of thousands) is not listed, and the message line says so, so that no
// directory holds the editor up for long.
//
// While the panel has the focus, in normal mode, keys go first to
// `[keys.explorer]` (the explorer_* commands); any key not bound there gives
// the focus back to the window and is then handled as usual (of a sequence
// begun there that comes to nothing, only the last key goes on). A file is
// opened in the window last edited, which then has the focus.
//
// Creating, renaming and deleting are typed commands that take names relative
// to the root (`:explorer-new`, `:explorer-rename`, `:explorer-delete`): the
// keys put one on the command line, filled in, and it asks in the dialog
// (popup_ask) before it acts; the `!` form acts. A name for a new entry that
// ends in a separator makes a directory, and the directories on its way are
// made as needed. Only files, links and empty directories are deleted. A
// failure is said in the message line; either way the tree is read again. A
// file open in a buffer that is renamed, itself or with its directory, stays
// open under its new name. One that is deleted stays open with its text,
// which a save writes again (disk_watch says it has gone).
#ifndef CELIX_EDITOR_EXPLORER_H
#define CELIX_EDITOR_EXPLORER_H

#include "base/base.h"
#include "core/grid.h"
#include "core/key.h"
#include "editor/keymap.h"
#include "editor/view.h"
#include "mem/arena.h"

typedef struct Editor Editor;

// Directories this far below the root are not opened.
#define EXPLORER_DEPTH_MAX 64
// The room one directory's listing has while it is read.
#define EXPLORER_LIST_BYTES MB(8)
// The room the tree has, in each of its two arenas.
#define EXPLORER_TREE_BYTES MB(64)

// An entry of the tree. The entries of a directory are next to one another,
// in the order shown.
typedef struct ExplorerNode {
    Str name;   // in the tree's arena; empty for the root
    i32 parent; // -1 for the root
    i32 first;  // a directory read: its entries are [first, first + count)
    i32 count;
    i32 depth; // 0 for the root
    bool is_dir;
    bool read;
    bool open; // read, and its entries shown
} ExplorerNode;

typedef struct ExplorerNodes {
    ExplorerNode *items;
    isize len;
    isize cap;
} ExplorerNodes;

typedef struct Explorer {
    // The tree, in arenas[slot]; reading it again builds it in the other.
    // Reserved when the explorer is first shown.
    Arena arenas[2];
    i32 slot;
    Arena listing;       // one directory's entries, while they are read
    Str root;            // a full path; empty until first shown
    ExplorerNodes nodes; // [0] is the root
    i32 selected;        // the node of the row chosen; 0 (the root) while there are no rows
    i32 scroll;          // the rows above the first one drawn
    i32 rows_shown;      // the rows of entries the last frame had room for
    i32 key_state;       // the position in its keymap
    bool show_hidden;
} Explorer;

void explorer_destroy(Explorer *x);

// True while keys go to the explorer: the panel is drawn and has the focus,
// in normal mode.
bool explorer_focused(const Editor *ed);
// Draws the panel, when it is shown and has room (panel_place): a title row
// with the root's name, and the rows of the tree below it, scrolled to the row
// chosen, which is marked (in `picker_selected` while it has the focus).
// While it has the focus the terminal's cursor is hidden (`f->cursor`).
MUST_CHECK Status explorer_render(Editor *ed, Grid *g, LayerFrame *f);

// Commands. Showing the explorer reads the tree; what cannot be read is said.
MUST_CHECK Status explorer_toggle(Editor *ed);        // shows and focuses it, or puts it away
MUST_CHECK Status explorer_focus(Editor *ed);         // shows it if need be, and focuses it
MUST_CHECK Status explorer_reveal(Editor *ed);        // that, with the current file chosen
MUST_CHECK Status explorer_leave(Editor *ed);         // gives the focus back to the window
MUST_CHECK Status explorer_next(Editor *ed);          // the row below
MUST_CHECK Status explorer_previous(Editor *ed);      // the row above
MUST_CHECK Status explorer_page_down(Editor *ed);     // a panel of rows down
MUST_CHECK Status explorer_page_up(Editor *ed);       // a panel of rows up
MUST_CHECK Status explorer_first(Editor *ed);         // the first row
MUST_CHECK Status explorer_last(Editor *ed);          // the last row
MUST_CHECK Status explorer_open(Editor *ed);          // opens the file, or opens or closes the directory
MUST_CHECK Status explorer_close_dir(Editor *ed);     // closes the directory, or the one it is in
MUST_CHECK Status explorer_new(Editor *ed);           // `:explorer-new <directory>/` on the command line
MUST_CHECK Status explorer_rename(Editor *ed);        // `:explorer-rename <entry>` on the command line
MUST_CHECK Status explorer_delete(Editor *ed);        // `:explorer-delete` of the entry chosen
MUST_CHECK Status explorer_refresh(Editor *ed);       // reads the tree again
MUST_CHECK Status explorer_toggle_hidden(Editor *ed); // lists hidden entries, or not

// Typed commands. A relative name is taken from the root (the working
// directory before the explorer is first shown). The forms without `!` ask
// first, and refuse at once where the `!` form would fail for a reason they
// can see (a name that is taken, a directory that is not empty).
MUST_CHECK Status explorer_typed_new(Editor *ed, Str argument);
MUST_CHECK Status explorer_typed_new_force(Editor *ed, Str argument);
// Renames the entry chosen in the explorer.
MUST_CHECK Status explorer_typed_rename(Editor *ed, Str argument);
MUST_CHECK Status explorer_typed_rename_force(Editor *ed, Str argument);
// Deletes the entry named, or the one chosen in the explorer if none is.
MUST_CHECK Status explorer_typed_delete(Editor *ed, Str argument);
MUST_CHECK Status explorer_typed_delete_force(Editor *ed, Str argument);

#endif
